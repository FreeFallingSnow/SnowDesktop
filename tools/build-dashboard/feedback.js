"use strict";

const $ = id => document.getElementById(id);
const pane = $("feedbackPane");
const actions = {add: "新增", update: "更新", close: "关闭", reopen: "重新打开", repeat: "再次出现"};
const sources = {report: "反馈", code: "源码核对", observed: "实际观察"};
const stateHints = {all: "查看所有反馈", open: "仍有问题要处理", closed: "由 Agent 复查，复发时重新打开"};
let view, selected = "all", sequence = 0, index = new Map(), linked = "";
const expanded = new Set(), histories = new Set();

function el(tag, text, cls) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  if (cls) node.className = cls;
  return node;
}

function field(parent, name, value) {
  if (!value) return;
  const block = el("div", null, "fb-field");
  block.append(el("h3", name), el("p", value));
  parent.append(block);
}

function evidence(parent, item, query) {
  const shared = view.shared.filter(e => e.issues.includes(item.id));
  const history = el("details", null, "fb-history");
  const docs = [...item.history, ...shared];
  const matching = query && docs.some(e => e.text.toLowerCase().includes(query));
  if (!docs.length) return;
  history.append(el("summary", "原始记录 · " + item.history.length + " 段" +
    (shared.length ? "，共同验证与背景 " + shared.length + " 段" : "")));
  function populate() {
    if (history.childElementCount > 1) return;
    for (const [name, group] of [["问题记录",item.history],["共同验证与背景",shared]]) {
      if (!group.length) continue;
      history.append(el("h3",name));
      for (const line of group) {
        const hit = query && line.text.toLowerCase().includes(query);
        const p = el("p", null, hit ? "fb-hit" : "");
        p.append(el("span", "原文 L" + line.line), document.createTextNode(line.text.replaceAll("**", "").replaceAll("\x60", "")));
        history.append(p);
      }
    }
  }
  history.open = Boolean(matching || histories.has(item.id));
  if (history.open) populate();
  history.ontoggle = () => {
    if (!history.isConnected) return;
    if (history.open) { populate(); histories.add(item.id); }
    else histories.delete(item.id);
  };
  parent.append(history);
}

function content(item, query) {
  const body = el("div", null, "fb-body");
  field(body, item.status === "closed" ? "关闭说明" : "当前进展", item.summary);
  field(body, "下一步", item.next);
  field(body, "Agent 后续复查", item.check);
  for (const e of item.events.slice().reverse()) {
    const event = el("div", null, "fb-event");
    event.append(el("h3", [new Date(e.utc).toLocaleString("zh-CN", {hour12:false}),
      actions[e.action], view.states[e.status], sources[e.source]].join(" · ")));
    event.append(el("p", e.summary));
    if (e.impact) event.append(el("p", "影响 · " + e.impact));
    if (e.proof) event.append(el("p", "依据 · " + e.proof));
    if (e.next) event.append(el("p", "后续 · " + e.next));
    if (e.check && e.rev !== item.rev) event.append(el("p", "Agent 复查 · " + e.check));
    event.append(el("small", ["任务 " + e.task, e.batch && "批次 " + e.batch,
      e.run && "Run " + e.run, e.commit && "提交 " + e.commit].filter(Boolean).join(" · ")));
    body.append(event);
  }
  if (item.baseline && item.events.length) {
    field(body, "迁入时 · " + view.states[item.baseline.status], [item.baseline.summary,item.baseline.next].join(" "));
  }
  if (item.originalTitle) {
    field(body, "原问题", item.originalTitle + (item.priorityAssigned ? "（原索引未列出，迁入时按 P1 归类）" : ""));
  }
  evidence(body, item, query);
  const foot = el("div", null, "fb-foot");
  const link = el("a", "此条链接");
  link.href = "#feedback/" + item.id;
  foot.append(el("code", "scripts\\build.bat feedback show " + item.id), link, el("small", "修订 " + item.rev));
  body.append(foot);
  return body;
}

function card(item, query) {
  const node = el("details", null, "fb-row");
  node.id = "fb-" + item.id;
  const head = el("summary");
  const tag = el("span", item.priority, "fb-priority " + item.priority);
  tag.title = {P0:"阻断交付", P1:"妨碍推进", P2:"增加操作"}[item.priority];
  const meta = el("div", null, "fb-meta");
  meta.append(tag, el("span", item.id), el("span", item.area));
  if (item.repeats) meta.append(el("span", "再次出现 " + item.repeats + " 次", "fb-repeat"));
  if (item.lastEvidenceDate) meta.append(el("time", item.lastEvidenceDate));
  const title = el("div", null, "fb-topic");
  title.append(el("h2", item.title), el("span", view.states[item.status], "fb-status " + item.status));
  head.append(meta, title, el("p", item.summary, "fb-description"));
  node.append(head);
  const fill = () => { if (node.childElementCount === 1) node.append(content(item, query)); };
  node.open = expanded.has(item.id);
  if (node.open) fill();
  node.ontoggle = () => {
    if (!node.isConnected) return;
    if (node.open) { expanded.add(item.id); fill(); }
    else {
      expanded.delete(item.id);
      if (linked === item.id) clearLink();
    }
  };
  return node;
}

function render() {
  if (!view) return;
  const query = $("fbSearch").value.trim().toLowerCase();
  const area = $("fbArea").value, priority = $("fbPriority").value, sort = $("fbSort").value;
  for (const button of $("fbStats").children) {
    button.setAttribute("aria-pressed", String(button.dataset.state === selected));
  }
  const matches = view.records.filter(r => (selected === "all" || r.status === selected)
    && (!area || r.area === area) && (!priority || r.priority === priority)
    && (!query || index.get(r.id).includes(query)));
  if (sort === "id") matches.sort((a,b) => Number(a.id.slice(3)) - Number(b.id.slice(3)));
  if (sort === "latest") matches.sort((a,b) => (b.updated || b.lastEvidenceDate || "").localeCompare(a.updated || a.lastEvidenceDate || ""));
  $("fbCount").textContent = (selected === "all" ? "全部反馈" : view.states[selected]) + " · " + matches.length + " 项";
  $("fbReset").hidden = !query && !area && !priority && selected === "all" && sort === "priority";
  const list = $("fbList");
  list.replaceChildren(...matches.map(item => card(item, query)));
  if (!matches.length) list.append(el("p", "没有匹配的反馈，试试其他关键词或清除筛选。", "fb-empty"));
}

function clearLink() {
  linked = "";
  if (!pane.hidden && location.hash.startsWith("#feedback/")) history.replaceState(null, "", "#feedback");
}
function defaults() {
  selected = "all";
  $("fbSearch").value = $("fbArea").value = $("fbPriority").value = "";
  $("fbSort").value = "priority";
}
function navigate() {
  const key = location.hash.split("/")[1] || "";
  if (!key) { linked = ""; return false; }
  if (!index.has(key)) throw new Error("未找到反馈 " + key + "，请返回协作反馈列表。");
  if (key === linked) return false;
  linked = key;
  defaults();
  expanded.add(key);
  render();
  const row = $("fb-" + key);
  row.scrollIntoView({block:"start"});
  row.firstElementChild.focus({preventScroll:true});
  return true;
}
function prepare() {
  const area = $("fbArea").value;
  $("fbArea").replaceChildren(new Option("全部类别", ""), ...view.areas.map(a => new Option(a, a)));
  $("fbArea").value = area;
  $("fbStats").replaceChildren();
  for (const [key, label] of Object.entries({all: "全部反馈", ...view.states})) {
    const b = el("button", null, key);
    b.dataset.state = key;
    b.title = stateHints[key];
    b.append(el("span", label), el("strong", key === "all" ? view.records.length : view.counts[key]));
    b.onclick = () => { selected = key; clearLink(); render(); };
    $("fbStats").append(b);
  }
  index = new Map(view.records.map(r => [r.id, [r.id, r.title, r.area, r.summary, r.next, r.check,
    r.originalTitle, r.originalSummary, r.originalStatus, ...r.history.map(h=>h.text),
    ...view.shared.filter(h=>h.issues.includes(r.id)).map(h=>h.text),
    ...r.events.flatMap(e=>Object.values(e))].join("\n").toLowerCase()]));
}
async function get(path) {
  const res = await fetch("/api/feedback" + path, {cache:"no-store"});
  if (!res.ok) throw new Error("暂时无法读取协作反馈，请检查本机服务或记录文件。");
  return res.json();
}
async function refresh(force=false) {
  const token = ++sequence;
  if (pane.hidden || document.hidden) return;
  try {
    const current = view && !force && await get("/revision");
    if (token !== sequence) return;
    const changed = !current || current.revision !== view.revision;
    if (changed) {
      const next = await get("");
      if (token !== sequence) return;
      view = next;
      prepare();
    }
    $("fbContent").hidden = false;
    $("fbError").hidden = true;
    if (!navigate() && changed) render();
    $("fbHealth").textContent = "已同步 · " + new Date().toLocaleTimeString("zh-CN", {hour12:false});
  } catch (e) {
    if (token !== sequence) return;
    $("fbHealth").textContent = "未同步";
    $("fbError").textContent = e.message;
    $("fbError").hidden = false;
  }
}

$("fbReset").onclick = () => { defaults(); clearLink(); render(); };
$("fbSearch").oninput = $("fbPriority").onchange = $("fbArea").onchange = $("fbSort").onchange =
  () => { clearLink(); render(); };
$("fbRefresh").onclick = () => refresh(true);
pane.addEventListener("visibilitychange", () => refresh());
document.addEventListener("visibilitychange", () => refresh());
setInterval(() => { if (!document.hidden && !pane.hidden) refresh(); }, 10000);
refresh();
