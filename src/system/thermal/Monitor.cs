using LibreHardwareMonitor.Hardware;
using System;
using System.Collections.Generic;
using System.IO.MemoryMappedFiles;
using System.Linq;
using System.Text;
using System.Threading;

internal static class Monitor
{
    // Shared layout with thermal_reader.h. The first word is the host heartbeat.
    private const int Slots = 32, Stride = 160;
    private static int Rank(string name, bool cpu)
    {
        var n = name.ToLowerInvariant();
        if (!cpu)
        {
            if (n.Contains("core")) return 1;
            if (n.Contains("hot spot") || n.Contains("hotspot")) return 2;
            if (n.Contains("soc")) return 3;
            return n.Contains("vr") ? 4 : 0;
        }
        if (n.Contains("distance")) return 0;
        if (n.Contains("tdie") || n.Contains("tctl") || n.Contains("package")) return 1;
        if (n.Contains("average") || n.Contains("cores")) return 2;
        if (n.Contains("ccd")) return 3;
        if (new[] { "soc", "vrm", "fan", "pump", "liquid", "coolant" }.Any(n.Contains)) return 0;
        return n.Contains("cpu") || n.Contains("core") ? 4 : 0;
    }

    private static int Read(IHardware hardware, bool cpu)
    {
        try
        {
            hardware.Update();
            int best = int.MaxValue, value = 0;
            foreach (var sensor in hardware.Sensors)
            {
                if (sensor.SensorType != SensorType.Temperature) continue;
                float t = sensor.Value ?? float.NaN;
                int rank = Rank(sensor.Name, cpu);
                if (!(t > 0 && t <= 150) || rank == 0 || rank > best) continue;
                int tenths = (int)Math.Round(t * 10);
                value = rank == best ? Math.Max(value, tenths) : tenths;
                best = rank;
            }
            return value;
        }
        catch (Exception) { return 0; }
    }

    private static int Vendor(HardwareType type)
    {
        switch (type)
        {
            case HardwareType.GpuAmd: return 0x1002;
            case HardwareType.GpuIntel: return 0x8086;
            case HardwareType.GpuNvidia: return 0x10de;
            default: return 0;
        }
    }

    private static void Run(MemoryMappedViewAccessor view, bool cpu, bool ordinary)
    {
        var computer = new Computer { IsCpuEnabled = cpu, IsGpuEnabled = !cpu };
        try
        {
            computer.Open();
            var devices = computer.Hardware.Where(h => cpu ? h.HardwareType == HardwareType.Cpu :
                Vendor(h.HardwareType) != 0).ToArray();
            var targets = new Dictionary<int, IHardware>();
            if (!cpu)
            {
                for (int i = 0; i < Slots; ++i)
                {
                    int offset = 8 + i * Stride;
                    int vendor = view.ReadInt32(offset);
                    if (vendor == 0) break;
                    var bytes = new byte[128];
                    view.ReadArray(offset + 8, bytes, 0, bytes.Length);
                    string name = Encoding.Unicode.GetString(bytes).TrimEnd('\0');
                    var matches = devices.Where(h => Vendor(h.HardwareType) == vendor &&
                        string.Equals(name, h.Name, StringComparison.OrdinalIgnoreCase)).ToArray();
                    if (matches.Length == 0 && view.ReadInt32(offset + 4) == 1)
                        matches = devices.Where(h => Vendor(h.HardwareType) == vendor).ToArray();
                    if (matches.Length == 1) targets[i] = matches[0];
                }
            }
            // Reject ambiguous aliases instead of duplicating a single GPU across adapters.
            var ambiguous = targets.GroupBy(t => t.Value).Where(g => g.Count() > 1)
                .SelectMany(g => g.Select(t => t.Key)).ToArray();
            foreach (int index in ambiguous) targets.Remove(index);
            int polls = 0;
            while (unchecked((uint)(Environment.TickCount - view.ReadInt32(0))) < 12000)
            {
                if (cpu) Publish(view, 0, devices.Select(h => Read(h, true)).DefaultIfEmpty().Max());
                else
                {
                    // The host keeps stable slot identities when the selected
                    // GPU changes. Older hosts leave the mask at zero.
                    uint mask = view.ReadUInt32(4);
                    foreach (var pair in targets)
                        if (mask == 0 || (mask & (1u << pair.Key)) != 0)
                            Publish(view, pair.Key, Read(pair.Value, false));
                }
                Thread.Sleep(2000);
                if (ordinary && ++polls % 5 == 0 && Authorization.Ready()) return;
            }
        }
        finally { computer.Close(); }
    }

    private static void Publish(MemoryMappedViewAccessor view, int index, int tenths)
    {
        long sample = ((long)(uint)Environment.TickCount << 32) | (uint)tenths;
        view.Write(8 + index * Stride + 136, sample);
    }

    private static int Main(string[] args)
    {
        try
        {
            if (args.Length == 1 && args[0] == "status") return Authorization.Status();
            if ((args.Length == 1 || args.Length == 2) && (args[0] == "enable" || args[0] == "disable"))
                return args.Length == 1 ? Authorization.Request(args[0]) :
                    Authorization.Configure(args[0] == "enable", args[1]);
            bool scheduled = args.Length == 3 && args[0] == "serve";
            if (scheduled) args = args.Skip(1).ToArray();
            if (args.Length != 2 || !Guid.TryParseExact(args[0], "B", out _) ||
                (args[1] != "cpu" && args[1] != "gpu")) return 2;
            if (!scheduled && Authorization.Delegate(args[0], args[1])) return 0;
            using (var map = MemoryMappedFile.OpenExisting("Local\\SnowThermal-" + args[0]))
            using (var view = map.CreateViewAccessor(0, 8 + Slots * Stride))
                Run(view, args[1] == "cpu", !scheduled);
            return 0;
        }
        catch (Exception) { return 1; }
    }
}
