const $ = id => document.getElementById(id);
const pane = $("reviewPane");
const labels = {
  unlisted:"未列入工程的实现", headersWithoutPath:"无可达包含路径的头文件",
  "single-function":"函数仅见一处", "single-state":"成员仅见一处", "disabled-branch":"停用分支",
  "sparse-setting":"低引用配置项", "image-no-literal":"图片未见直接引用", "image-indirect":"图片间接引用",
  "language-dynamic":"动态语言键", "language-no-literal":"语言键未见直接引用",
  "misc-include-cleaner":"直接包含检查", "complex-function":"函数复杂度", clone:"重复片段",
  "app-root":"直接依赖 DesktopApp", "app-internal":"引用应用内部实现", "settings-bridge":"设置与 WinUI 依赖",
  "app-state-write":"跨模块写入应用状态", "module-cycle":"模块循环", "file-cycle":"文件循环",
  "docs-manifest":"清单文档核对", "feature-export":"能力导出差异"
};
function ruleName(rule) {
  const parts = /^release-(\w+)-(.+)$/.exec(rule);
  if (!parts) return labels[rule] || rule;
  const kind = {lua:"Lua API", capability:"能力", manifest:"清单字段", setting:"配置项",
    protocol:"控制协议", package:"组件包", cli:"命令行"}[parts[1]] || parts[1];
  return (({added:"新增", changed:"变更", "removed-or-renamed":"移除或改名"})[parts[2]] || parts[2]) + " · " + kind;
}
function make(tag, text, cls) {
  const node = document.createElement(tag);
  if (text) node.textContent = text;
  if (cls) node.className = cls;
  return node;
}
function options(id, all, choices) {
  const select = $(id), value = select.value;
  select.replaceChildren(new Option(all,""), ...Object.entries(choices).map(([k,v]) => new Option(v,k)));
  if (Object.hasOwn(choices,value)) select.value = value;
}
let view, index, state = "pending", linked = "", limit = 80, generation = 0;
const expanded = new Set();
function priority(key) {
  return (key === "unrated" ? "" : key + " · ") + view.priorities[key];
}
function historyOf(row) {
  const box = make("div", null, "sr-history");
  const actions = {add:"首次检出", evidence:"更新证据", decide:"处理决定"};
  for (const e of row.events.slice().reverse()) {
    const item = make("div");
    const meta = [actions[e.action], view.states[e.status], e.priority && priority(e.priority),
      new Date(e.utc).toLocaleString("zh-CN", {hour12:false}), e.task];
    item.append(make("small",meta.filter(Boolean).join(" · ")), make("p",e.summary));
    if (e.proof && e.proof !== e.summary) item.append(make("p",e.proof,"sr-proof"));
    box.append(item);
  }
  const footer = make("div",null,"sr-footer");
  const link = make("a","此条链接");
  link.href = "#review/" + row.id;
  footer.append(make("code","scripts\\build.bat review show " + row.id),make("small","修订 " + row.rev),link);
  box.append(footer);
  return box;
}
function card(row) {
  const node = make("details",null,"sr-card");
  node.id = row.id;
  const head = make("summary"), meta = make("div",null,"sr-meta");
  meta.append(make("span",row.id), make("span",row.area), make("span",row.rule),
    make("span",priority(row.priority),row.priority), make("span",view.states[row.status], "sr-status " + row.status));
  const subject = row.title.slice(row.rule.length + 3);
  const title = subject === row.path ? row.path.split("/").pop() : subject;
  const metric = row.proof.split(" · ").slice(3).join(" · ");
  head.append(meta,make("h2",ruleName(row.rule) + "  ·  " + title),
    make("code",row.path + (row.line ? ":" + row.line : "") + (metric ? "  ·  " + metric : "")));
  if (row.decision) head.append(make("p",(row.status === "recheck" ? "上次决定 · " : "处理决定 · ") + row.decision));
  node.append(head);
  const fill = () => { if (node.childElementCount === 1) node.append(historyOf(row)); };
  if (expanded.has(row.id)) { node.open = true; fill(); }
  node.ontoggle = () => {
    if (!node.isConnected) return;
    if (node.open) { expanded.add(row.id); fill(); }
    else {
      expanded.delete(row.id);
      if (linked === row.id) clearLink();
    }
  };
  return node;
}
function rules() {
  const section = $("srSection").value;
  const keys = new Set(view.records.filter(r => !section || r.section === section).map(r => r.rule));
  options("srRule","全部规则",Object.fromEntries([...keys].map(k => [k,ruleName(k)])));
}
function prepare() {
  options("srSection","全部范围",view.sections);
  options("srPriority","全部优先级",Object.fromEntries(Object.keys(view.priorities).map(k => [k,priority(k)])));
  rules();
  index = new Map(view.records.map(r => [r.id,[r.id,r.title,r.path,r.area,ruleName(r.rule),
    ...r.events.flatMap(e => [e.task,e.summary,e.proof])].join("\n").toLowerCase()]));
  const counts = {...view.counts, pending:view.counts.open + view.counts.recheck, all:view.records.length};
  $("srStates").replaceChildren(...Object.entries({pending:"待审查", ...view.states, all:"全部"}).map(([key,label]) => {
    const button = make("button",label);
    button.dataset.state = key;
    button.append(make("strong",counts[key].toLocaleString("zh-CN")));
    button.onclick = () => { state = key; filter(); };
    return button;
  }));
}
function render() {
  const query = $("srSearch").value.trim().toLowerCase();
  const exact = /^sr-[0-9]{3,9}$/.test(query);
  const section = $("srSection").value, rule = $("srRule").value, level = $("srPriority").value;
  const rows = view.records.filter(r => (state === "all" || state === r.status ||
    (state === "pending" && ["open","recheck"].includes(r.status))) &&
    (!section || section === r.section) && (!rule || rule === r.rule) &&
    (!level || level === r.priority) && (exact ? r.id.toLowerCase() === query : index.get(r.id).includes(query)));
  const order = Object.keys(view.priorities);
  const compare = {path:(a,b) => a.path.localeCompare(b.path) || a.line-b.line,
    latest:(a,b) => b.updated.localeCompare(a.updated),
    priority:(a,b) => order.indexOf(a.priority)-order.indexOf(b.priority)}[$("srSort").value];
  if (compare) rows.sort(compare);
  for (const button of $("srStates").children) button.setAttribute("aria-pressed", String(button.dataset.state === state));
  $("srCount").textContent = rows.length + " 条记录 · " + new Set(rows.map(r => r.path)).size + " 个文件";
  const visible = rows.slice(0,limit), target = linked && rows.find(r => r.id === linked);
  if (target && !visible.includes(target)) visible.unshift(target);
  const list = $("srList");
  list.replaceChildren(...visible.map(card));
  if (!rows.length) list.append(make("p","当前筛选下没有记录。选择“全部”可查询已处理的记录。"));
  $("srMore").hidden = rows.length <= visible.length;
  $("srMore").textContent = "继续显示 · 剩余 " + (rows.length - visible.length) + " 条";
}
function clearLink() {
  linked = "";
  if (location.hash.startsWith("#review/")) history.replaceState(null,"","#review");
}
function filter() {
  clearLink();
  limit = 80;
  render();
}
function reset() {
  $("srSection").value = $("srSearch").value = $("srRule").value = $("srPriority").value = "";
  $("srSort").value = "id";
  state = "pending";
  rules();
}
async function get(path) {
  const response = await fetch("/api/review"+path, {cache:"no-store"});
  if (!response.ok) throw new Error("静态审查记录读取失败，请检查本机服务或记录文件。");
  return response.json();
}
async function refresh(force = false) {
  const token = ++generation;
  if (pane.hidden || document.hidden) return;
  try {
    const changed = !view || force || (await get("/revision")).revision !== view.revision;
    if (token !== generation) return;
    if (changed) {
      const next = await get("");
      if (token !== generation) return;
      view = next;
      prepare();
    }
    $("srContent").hidden = false;
    const id = location.hash.split("/")[1] || "";
    if (id && !index.has(id)) {
      reset();
      state = "all";
      $("srSearch").value = id;
      filter();
    } else if (id && id !== linked) {
      reset();
      state = "all";
      linked = id;
      expanded.add(id);
      render();
      $(id).scrollIntoView({block:"start"});
      $(id).firstElementChild.focus({preventScroll:true});
    } else if (changed || linked !== id) {
      if (linked && !id) reset();
      linked = id;
      render();
    }
    $("srError").hidden = true;
    $("srHealth").textContent = "已同步 · " + new Date().toLocaleTimeString("zh-CN",{hour12:false});
  } catch (error) {
    if (token !== generation) return;
    $("srHealth").textContent = "未同步";
    $("srError").hidden = false;
    $("srError").textContent = error.message;
  }
}
$("srMore").onclick = () => { limit += 80; render(); };
$("srSection").onchange = () => { rules(); filter(); };
$("srSearch").oninput = $("srRule").onchange = $("srPriority").onchange = $("srSort").onchange = filter;
$("srReset").onclick = () => { reset(); filter(); };
$("srRefresh").onclick = () => refresh(true);
pane.addEventListener("visibilitychange", () => refresh());
document.addEventListener("visibilitychange", () => refresh());
setInterval(() => { if (!pane.hidden && !document.hidden) refresh(); },10000);
refresh();
