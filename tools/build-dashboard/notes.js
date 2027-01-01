"use strict";
const $ = id => document.getElementById(id);
const sections = {feature: "新功能", improvement: "优化", fix: "Bug 修复", "widget-api": "组件 API"};
const kinds = {...sections, internal: "内部调整"};
const states = {include: "纳入", hold: "暂缓", ignore: "忽略", withdraw: "已撤回", merged: "已合并"};
const evidence = {pending: "未单列验证", checked: "已核对", user: "用户实测", failed: "验证失败"};
const channels = {development: "整个分支", since: "上次公开发版至今", steam: "Steam 手选范围", github: "GitHub 正式版",
  test: "测试版到测试版", candidate: "正式版到测试版", public: "正式版到正式版", review: "本次 CSV"};
const pane = $("notesPane");
const modes = ["public", "test", "candidate", "review"];
function segments(mode) {
  return (data?.steam?.options || []).filter(o => o.value.startsWith(mode + "-"));
}
function selectRange(mode, value) {
  const items = segments(mode);
  $("rangeLabel").hidden = !items.length;
  options("segment", items.map(o => [o.value, o.label.split(" · ").pop()]), value);
}
function changeRange(mode, segment) {
  $("channel").value = mode;
  selectRange(mode, segment);
  refresh(true);
}
const labels = {add: "新增", edit: "修订", absorb: "合入", merge: "合并"};
let data, tab = "entries", gen = 0, sourceIndex = new Map();

function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text != null) node.textContent = text;
  if (className) node.className = className;
  return node;
}
function options(id, items, selected) {
  $(id).replaceChildren(...items.map(([value, title]) => new Option(title, value)));
  if (items.some(([key]) => key === selected)) $(id).value = selected;
}
function when(utc) {
  return new Date(utc).toLocaleString("zh-CN", {hour12:false});
}
function go(next, filter = "all") {
  tab = next;
  const choices = tab === "sources" ? {all:"全部提交", pending:"待整理", done:"已关联"}
    : {all:"全部条目", visible:"纳入预览", ...sections,
       review:"待核对", hold:"暂缓", ignore:"已忽略", withdraw:"已撤回", merged:"已合并"};
  options("filter", Object.entries(choices), filter);
  $("search").value = "";
  for (const btn of $("tabs").children) btn.setAttribute("aria-pressed", String(btn.dataset.tab === tab));
  $("preview").hidden = tab !== "preview";
  $("filters").hidden = $("records").hidden = tab === "preview";
  renderRecords();
}
function missingFields(row) {
  if (!row.visible) return [];
  return [!row.enTitle && "英文标题", row.detail && !row.enDetail && "英文详情"].filter(Boolean);
}
function review(row) {
  return row.eligible && (row.state === "hold" || (row.state === "include" &&
    (missingFields(row).length || row.conflict || row.evidence === "failed" || row.omission?.startsWith("待核对") ||
      (!row.omission && row.kind === "fix" && row.evidence === "pending"))));
}
function card(key, title, badges, footer, open) {
  const node = el("details"), summary = el("summary"), body = el("div", null, "body");
  node.dataset.key = key;
  const line = el("div", null, "line");
  for (const [text, cls] of badges) line.append(el("span", text, "pill " + cls));
  summary.append(line, el("h3", title), el("div", footer, "line"));
  node.append(summary, body);
  node.open = open.has(key);
  return {node, body};
}
function addSource(parent, source) {
  const p = el("p");
  p.append(el("code", source.sha.slice(0, 12)), " · " + source.subject);
  parent.append(p);
  if (source.task) parent.append(el("small", "任务 " + (source.taskName ? source.taskName + " · " : "") + source.task +
    (source.batch ? " · 批次 " + source.batch + " · 修订 " + source.edit : "")));
  for (const check of source.checks) {
    parent.append(el("p", "同一候选的验收 · " + (check.status === "passed" ? "通过" : "失败") +
      " · " + check.id + " · " + when(check.utc)));
  }
}
function entryCard(r, open) {
  const badges = [[kinds[r.kind], r.kind], [r.omission ? "本稿略过" : states[r.state], ""],
    [evidence[r.evidence], review(r) ? "warn" : ""]];
  if (r.section !== r.kind) badges.unshift([sections[r.section], ""]);
  if (!r.eligible) badges.push(["其他渠道", ""]);
  if (r.into) badges.push(["合入 " + r.into, ""]);
  if (r.conflict) badges.push(["存在未复核的失败记录", "warn"]);
  if (r.omission) badges.push([r.omission, review(r) ? "warn" : ""]);
  const {node, body} = card(r.id, r.title || r.reason, badges,
    r.refs.length + " 笔提交 · " + r.tasks.length + " 个任务 · 第 " + r.rev + " 次记录", open);
  if (r.detail) body.append(el("p", r.detail));
  body.append(el("p", "条目 " + r.id + " · " + r.channels.map(k => k === "steam" ? "Steam" : "GitHub").join(" / ")));
  if (r.tasks.length) body.append(el("p", "关联任务 " + r.tasks.join("、")));
  if (r.proof) body.append(el("p", "验证依据 · " + r.proof));
  if (r.introduced) body.append(el("p", "问题引入于 " + r.introduced.slice(0, 12)));
  body.append(el("h4", "变更过程"));
  for (const event of r.history.slice().reverse()) {
    body.append(el("p", when(event.utc) + " · " + labels[event.action] + " · " +
        states[event.state] + (event.into ? " → " + event.into : "") + " · " +
        [event.title, event.detail, event.reason].filter(Boolean).join(" ")));
  }
  body.append(el("h4", "来源提交"));
  for (const sha of r.refs) addSource(body, sourceIndex.get(sha));
  return node;
}
function commitCard(c, open) {
  const done = c.entries.length > 0;
  const {node, body} = card(c.sha, c.subject, [[done ? "已关联" : "待整理", done ? "" : "warn"]],
    c.sha.slice(0, 12) + " · " + (c.task || "未登记任务"), open);
  addSource(body, c);
  if (done) {
    body.append(el("h4", "对应条目"));
    for (const name of c.entries) {
      const row = data.rows.find(r => r.id === name);
      body.append(el("p", states[row.state] + " · " + name + " · " + (row.title || row.reason)));
    }
  }
  return node;
}
function renderRecords() {
  if (!data) return;
  if (tab === "preview") return preview();
  const key = $("filter").value, query = $("search").value.trim().toLowerCase();
  const entries = tab === "entries", list = entries ? data.rows : data.commits;
  const matches = list.filter(item => {
    if (key !== "all") {
      if (entries && !(item.state === key || item.section === key || (key === "visible" && item.visible)
        || (key === "review" && review(item)))) return false;
      if (!entries && ((key === "done") !== Boolean(item.entries.length))) return false;
    }
    return !query || JSON.stringify(item).toLowerCase().includes(query) ||
      (entries && item.refs.some(s => (sourceIndex.get(s).taskName || "").toLowerCase().includes(query)));
  });
  const open = new Set([...$("records").querySelectorAll("details[open]")].map(n => n.dataset.key));
  const render = entries ? entryCard : commitCard;
  $("records").replaceChildren(...matches.map(r => render(r, open)));
  if (matches.length) return;
  const empty = el("div", null, "empty");
  if (query || key !== "all") {
    empty.append(el("h3", "没有匹配的记录"));
  } else if (entries) {
    empty.append(el("h3", "还没有整理好的更新条目"),
      el("p", data.pending ? "有 " + data.pending + " 笔提交等待整理，先核对它们对用户的影响。" : "这个范围内还没有开发提交。"));
    if (data.pending) {
      const jump = el("button", "查看待整理提交");
      jump.onclick = () => go("sources", "pending");
      empty.append(jump);
    }
  } else empty.append(el("h3", "所选范围内没有提交"));
  $("records").append(empty);
}

function preview() {
  const format = $("format").value, text = data.drafts[format];
  const since = data.segment === "since-public";
  for (const button of $("previewRanges").children) {
    const branch = button.dataset.range === "development";
    button.setAttribute("aria-pressed", String(branch ? data.channel === "development" : since));
    button.disabled = !branch && !data.steam.sincePublic;
  }
  $("baselineNotice").hidden = data.steam.sincePublic;
  $("copy").disabled = $("download").disabled = !text;
  const range = since ? "仅含 Steam 正式版 Build " + data.steam.latest.build + " 之后已登记的提交。"
    : data.channel === "development" ? "按整个分支预览，可能包含已发布的内容。" : data.label || channels[data.channel];
  $("warning").textContent = "仅供审阅 · " + (data.pending ? data.pending + " 笔提交待整理 · " : "") + range;
  const box = $("draft");
  box.replaceChildren();
  if (!text) {
    box.append(el("p", data.drafts.zh ? "请补齐以下译文后再导出双语稿。" :
      since && !data.commits.length ? "上次公开发版后还没有新的提交。" : "当前范围内还没有纳入公告的条目。"));
    for (const row of data.rows) {
      const fields = missingFields(row);
      if (fields.length) box.append(el("p", row.id + " · r" + row.rev + " · " + fields.join("、") + " · " + row.title));
    }
  } else if (format === "zh") {
    let last = "";
    for (const row of data.rows.filter(r => r.visible)) {
      if (last !== row.section) box.append(el("h2", sections[row.section]));
      last = row.section;
      const p = el("p");
      p.append(el("strong", row.title), " " + row.detail);
      box.append(p);
    }
  } else box.append(el("pre", text));
}

function render() {
  $("scope").textContent = (data.label || channels[data.channel]) + " · " + data.base.slice(0, 10) + "（不含）→ " +
    data.target.slice(0, 10) + "（含）";
  $("scope").title = data.base + " → " + data.target + " · 最近变更 " + when(data.updated);
  const status = $("steamStatus"), steam = data.steam || {};
  const unrecorded = (steam.history || []).filter(r => !r.recorded).length;
  $("notesInfoLabel").textContent = "Steam 发布与比较范围" +
    (unrecorded ? " · " + unrecorded + " 次待补登记" : "") + (steam.warnings?.length ? " · 待核对" : "");
  status.replaceChildren();
  for (const [label, build] of [["正式版", steam.latest], ["测试版", steam.lastTest]]) {
    if (!build) continue;
    const row = el("div", null, "build-line");
    row.append(label, el("strong", build.build));
    row.title = when(build.time * 1000) + " · " + (build.source || "源码待核对");
    status.append(row);
  }
  if (!status.children.length) status.append(el("p", "还没有可核对的构建。"));
  for (const p of (steam.history || []).slice().reverse()) {
    const item = el("button", p.build + " · " + (p.recorded ? "已登记" : "待补登记"), "public-build");
    item.title = when(p.time * 1000) + " · " + p.source;
    item.disabled = !segments("public").some(s => s.value === "public-" + p.build);
    item.onclick = () => {
      changeRange("public", "public-" + p.build);
      $("scope").scrollIntoView({block:"nearest"});
    };
    status.append(item);
  }
  for (const message of steam.warnings || []) status.append(el("p", message, "alert"));
  $("metrics").replaceChildren();
  for (const [name, count, page, key] of [
    ["纳入预览", data.rows.filter(r => r.visible).length, "entries", "visible"],
    ["待核对条目", data.rows.filter(review).length, "entries", "review"],
    ["待整理提交", data.pending, "sources", "pending"],
    ["全部提交", data.commits.length, "sources", "all"]]) {
    const btn = el("button", name, key === "visible" ? "accent" : "");
    btn.append(el("strong", count));
    btn.onclick = () => go(page, key);
    $("metrics").append(btn);
  }
  $("facts").replaceChildren();
  const mode = data.segment?.split("-")[0] || data.channel;
  for (const [k,v] of [["渠道",channels[mode]], ["基线",data.base], ["目标",data.target],
      ["更新条目",data.rows.length], ["记录修订",data.revision]]) {
    const dd = el("dd", typeof v === "string" && v.length === 40 ? v.slice(0,12) : v);
    dd.title = String(v);
    $("facts").append(el("dt", k), dd);
  }
  $("shipped").replaceChildren();
  if (data.mappedBase !== data.base) {
    $("facts").append(el("dt", "跨版本衔接"), el("dd", data.mappedBase.slice(0,12)));
  }
  if (!data.publications.length) $("shipped").textContent = "还没有归档的公告稿。";
  for (const p of data.publications.slice().reverse()) {
    const item = el("p", channels[p.channel] + " · " + p.label + " · " + Object.keys(p.entries).length + " 条");
    item.title = p.proof + " · " + p.target;
    $("shipped").append(item);
  }
  renderRecords();
}

async function get(path) {
  const response = await fetch("/api/notes" + path, {cache:"no-store"});
  if (response.status === 404 && path.includes("/steam/")) {
    throw new Error("这段发布范围已变更，请重新选择比较范围。");
  }
  if (!response.ok) throw new Error("无法读取更新记录，请检查协作服务或版本范围。");
  return response.json();
}
async function refresh(manual = false) {
  const request = ++gen;
  const actions = $("preview").querySelector(".tools");
  if (manual) actions.inert = true;
  try {
    const info = await get("");
    if (request !== gen) return;
    const version = $("version").value || info.current || info.versions[0];
    if (manual || !$("version").options.length || $("version").options.length !== info.versions.length) {
      options("version", info.versions.map(v => [v, v]), version);
    }
    if (!info.versions.length) throw new Error("当前还没有记录。请在主仓库执行 scripts\\build.bat notes sync。");
    const selected = $("version").value;
    const mode = data && data.version === selected ? $("channel").value : "development";
    const segment = mode === "since" ? "since-public" : modes.includes(mode) ? $("segment").value : "";
    const result = await get("/" + selected + "/" + (segment ? "steam/" + segment : mode));
    if (request !== gen) return;
    const changed = !data || result.revision !== data.revision || result.version !== data.version ||
      result.channel !== data.channel || result.segment !== data.segment;
    $("error").hidden = true;
    $("health").textContent = "已同步 · " + new Date().toLocaleTimeString("zh-CN", {hour12:false});
    $("content").hidden = false;
    if (!changed && !manual) return;
    data = result;
    sourceIndex = new Map(data.commits.map(c => [c.sha, c]));
    const available = ["development", ...(data.steam.sincePublic ? ["since"] : []),
      ...data.channels.filter(c => c !== "development"), ...modes.filter(k => segments(k).length)];
    options("channel", available.map(c => [c, channels[c]]), mode);
    selectRange(mode, segment);
    render();
  } catch (err) {
    if (request !== gen) return;
    $("health").textContent = "未同步";
    $("content").hidden = true;
    $("error").hidden = false;
    $("error").textContent = err.message;
  } finally {
    if (request === gen) actions.inert = false;
  }
}

$("refresh").onclick = () => refresh(true);
$("version").onchange = $("segment").onchange = () => refresh(true);
$("channel").onchange = () => changeRange($("channel").value);
for (const button of $("previewRanges").children) button.onclick = () => {
  if ($("channel").value !== button.dataset.range) changeRange(button.dataset.range);
};
$("search").oninput = $("filter").onchange = renderRecords;
$("format").onchange = preview;
for (const btn of $("tabs").children) btn.onclick = () => go(btn.dataset.tab);
$("copy").onclick = async () => {
  try {
    await navigator.clipboard.writeText(data.drafts[$("format").value]);
    $("warning").textContent = "草稿已复制。";
  } catch { $("warning").textContent = "无法使用剪贴板，请下载草稿。"; }
};
$("download").onclick = () => {
  const format = $("format").value;
  const a = el("a");
  a.href = URL.createObjectURL(new Blob([data.drafts[format] + "\n"], {type:"text/plain;charset=utf-8"}));
  a.download = "SnowDesktop-" + data.version + "-" + (data.segment || data.channel) + "-" + format + (format === "steam" ? ".txt" : ".md");
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 2000);
};
go("entries");
function visibleRefresh() {
  if (pane.hidden || document.hidden) { gen++; return; }
  refresh();
}
let compact;
new ResizeObserver(([entry]) => {
  if (!entry.contentRect.width) return;
  const next = entry.contentRect.width <= 840;
  if (next !== compact) $("notesInfo").open = !next;
  compact = next;
}).observe(pane);
pane.addEventListener("visibilitychange", visibleRefresh);
document.addEventListener("visibilitychange", visibleRefresh);
visibleRefresh();
setInterval(() => { if (!document.hidden && !pane.hidden) refresh(); }, 10000);
