using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Threading;

internal static class Authorization
{
    private static readonly string Sid = WindowsIdentity.GetCurrent().User.Value;
    private static readonly string Name = "SnowDesktop.Thermal-" + Sid;
    private static readonly string Folder = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), Name);
    private const string Image = "SnowDesktop.Thermal.exe";
    private const string Arguments = "serve $(Arg0) $(Arg1)";
    private static string Installed => Path.Combine(Folder, Image);
    private static bool Elevated => new WindowsPrincipal(WindowsIdentity.GetCurrent())
        .IsInRole(WindowsBuiltInRole.Administrator);

    private static dynamic Scheduler()
    {
        dynamic service = Activator.CreateInstance(Type.GetTypeFromProgID("Schedule.Service"));
        service.Connect();
        return service;
    }

    private static dynamic Find(dynamic root)
    {
        try { return root.GetTask(Name); }
        catch (COMException e) when ((uint)e.ErrorCode == 0x80070002) { return null; }
        catch (FileNotFoundException) { return null; }
    }

    private static bool Matches(dynamic task)
    {
        if (task == null) return false;
        dynamic definition = task.Definition;
        return definition.Actions.Count == 1 && definition.Actions[1].Type == 0 &&
            string.Equals((string)definition.Actions[1].Path, Installed, StringComparison.OrdinalIgnoreCase) &&
            definition.Actions[1].Arguments == Arguments && definition.Principal.RunLevel == 1 &&
            definition.Triggers.Count == 0;
    }

    // Keep in sync with ThermalAuthorization in thermal_authorization.h.
    internal static int Status()
    {
        dynamic task = Find(Scheduler().GetFolder("\\"));
        if (task == null) return 0;
        if (!Matches(task) || !task.Enabled || !File.Exists(Installed)) return 11;
        return FileVersionInfo.GetVersionInfo(Installed).FileVersion ==
            FileVersionInfo.GetVersionInfo(typeof(Authorization).Assembly.Location).FileVersion ? 10 : 12;
    }

    internal static int Configure(bool enable, string sid)
    {
        if (!Elevated || sid != Sid) return 1;
        dynamic service = Scheduler();
        dynamic root = service.GetFolder("\\");
        dynamic old = Find(root);
        if (old != null)
        {
            if (!Matches(old)) return 1;
            old.Stop(0);
            root.DeleteTask(Name, 0);
        }
        if (Directory.Exists(Folder))
        {
            if ((File.GetAttributes(Folder) & FileAttributes.ReparsePoint) != 0) return 1;
            // Never recurse or follow directory links when removing the private copy.
            foreach (string file in Directory.GetFiles(Folder))
            {
                if (!IsPayload(file)) return 1;
                File.Delete(file);
            }
            Directory.Delete(Folder);
        }
        if (!enable) return 0;
        Directory.CreateDirectory(Folder);
        foreach (string file in Directory.GetFiles(AppDomain.CurrentDomain.BaseDirectory).Where(IsPayload))
            File.Copy(file, Path.Combine(Folder, Path.GetFileName(file)));

        dynamic def = service.NewTask(0);
        def.Principal.UserId = Sid;
        def.Principal.LogonType = 3;
        def.Principal.RunLevel = 1;
        def.Settings.AllowDemandStart = true;
        def.Settings.DisallowStartIfOnBatteries = false;
        def.Settings.StopIfGoingOnBatteries = false;
        def.Settings.MultipleInstances = 0;
        def.Settings.ExecutionTimeLimit = "PT0S";
        dynamic action = def.Actions.Create(0);
        action.Path = Installed;
        action.WorkingDirectory = Folder;
        action.Arguments = Arguments;
        string acl = "O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;" + Sid + ")";
        root.RegisterTaskDefinition(Name, def, 2 | 16, Sid, null, 3, acl);
        return 0;
    }

    private static bool IsPayload(string path)
    {
        string name = Path.GetFileName(path);
        return name == Image || name == Image + ".config" || name == "LICENSE" ||
            name.EndsWith(".dll", StringComparison.OrdinalIgnoreCase);
    }

    internal static int Request(string operation)
    {
        var start = new ProcessStartInfo(typeof(Authorization).Assembly.Location, operation + " " + Sid)
        {
            UseShellExecute = true, Verb = "runas", WorkingDirectory = AppDomain.CurrentDomain.BaseDirectory
        };
        using (var process = Process.Start(start))
            return process.WaitForExit(60000) ? process.ExitCode : 1;
    }

    internal static bool Ready()
    {
        try { return !Elevated && Status() == 10; }
        catch (Exception) { return false; }
    }

    internal static bool Delegate(string token, string mode)
    {
        if (Elevated) return false;
        try
        {
            dynamic task = Find(Scheduler().GetFolder("\\"));
            if (!Matches(task) || !task.Enabled) return false;
            dynamic instance = task.Run(new string[] { token, mode });
            while (instance.State == 4 || instance.State == 2)
            {
                Thread.Sleep(1000);
                instance.Refresh();
            }
            return true;
        }
        catch (Exception) { return false; }
    }
}
