import assert from "node:assert/strict";
import { registerHooks } from "node:module";
import { test } from "node:test";

// Node's TS stripping needs an extension; NSH's TS imports are extensionless.
const planUrl = new URL("./markdown-preview-plan.ts", import.meta.url);
const hooks = registerHooks({
  resolve(specifier, context, nextResolve) {
    const local = context.parentURL === planUrl.href
      ? ["./load-budget", "./markdown-table", "./preview-layout", "./markdown-reading-position"].includes(specifier)
      : context.parentURL === new URL("./preview-layout.ts", import.meta.url).href &&
        ["./markdown-table", "./ui/preview-theme"].includes(specifier);
    return nextResolve(local ? specifier + ".ts" : specifier, context);
  },
});
const { firstMarkdownFrame, markdownOpeningSource, openingMarkdownHeadings, planMarkdownPreview, plainBlockName, plainBlockText,
  sectionSize, stageMarkdownPreview, tableBlockName } = await import(planUrl.href);
hooks.deregister();
const { markdownLineCount, markdownRowAt, markdownRowLines } = await import("./markdown-reading-position.ts");

const text = text => ({ type: "text", text });
const paragraph = (...content) => ({ type: "paragraph", content });
const heading = (title, level = 1) => ({ type: "heading", level, content: [text(title)] });
const reference = { type: "link", url: "https://example.com", content: [text("reference")] };
const placeholder = data => ({ type: "custom", name: plainBlockName, data });
const formatted = plan => {
  assert.equal(plan.kind, "formatted");
  return plan;
};

test("reading position follows rendered blocks instead of counting blank or code lines as prose", () => {
  const source = [
    "# Intro", "", "**First** [link](https://example.com)", "", "```md", "# Later", "example", "```",
    "", "Later", "-----", "", "A new paragraph", "wrapped onto another source line", "", "Last passage",
  ].join("\r\n");
  const plan = formatted(planMarkdownPreview(source, () => ({
    blocks: [heading("Intro"), paragraph(text("First link")),
      {type:"codeBlock",language:"md",code:"# Later\nexample\n"},heading("Later",2),
      paragraph(text("A new paragraph wrapped onto another source line")),paragraph(text("Last passage"))],
  }), undefined, true, true));
  assert.deepEqual(plan.sections.map(row => row.sourceLine),[0,2,4,9,12,15]);
  const lines = markdownRowLines(plan.sections,markdownLineCount(source));
  assert.deepEqual(markdownRowAt(lines,9),{index:3,fraction:0});
  assert.deepEqual(markdownRowAt(lines,6),{index:2,fraction:0.4});
  assert.deepEqual(markdownRowAt(lines,15),{index:5,fraction:0});
});

test("unknown rows interpolate between known passages, not across the entire document", () => {
  const lines = markdownRowLines([{sourceLine:0},{sourceLine:5},{},{sourceLine:9},{sourceLine:80}],100);
  assert.deepEqual(lines,[0,5,7,9,80,100]);
  assert.deepEqual(markdownRowAt(lines,8),{index:2,fraction:0.5});
  assert.equal(markdownRowAt([0],0),undefined);
});

// Feed the planner the parsed TextViewDocument shape. The NSH parser isn't
// available in Node; these fixtures include its resolved links and footnotes.
function planFixture(markdown, document) {
  const calls = [];
  const plan = planMarkdownPreview(markdown, (input, options) => {
    calls.push([input, options]);
    return document;
  });
  assert.deepEqual(calls, [[markdown, { html: false, images: false }]], "parse the full Markdown source once");
  return plan;
}

test("a large table remains a single grid, with surrounding formatting and references intact", () => {
  const rows = Array.from({ length: 600 }, (_, i) => [String(i), "内容"]);
  const table = ["| Row | Content |", "| --- | --- |", ...rows.map(row => `| ${row.join(" | ")} |`)].join("\r\n");
  const intro = paragraph(text("Regular "), { type: "strong", content: [text("paragraph")] });
  const outro = paragraph(text("After the table, see the "), reference, text("."));
  const markdown = [
    "# Document", "", "Regular **paragraph**", "", table, "",
    "After the table, see the [reference][ref].", "", "[ref]: https://example.com",
  ].join("\r\n");
  const block = { type:"table", head:["Row", "Content"].map(value => ({content:[text(value)]})),
    rows:rows.map(row => row.map(value => ({content:[text(value)]}))) };
  const plan = formatted(planFixture(markdown, { blocks:[heading("Document"), intro, block, outro] }));
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks),
    [heading("Document"), intro, { type:"custom", name:tableBlockName, data:0 }, outro]);
  assert.deepEqual(plan.plainBlocks, []);
  assert.deepEqual(plan.tables, [block]);
  assert.equal(plan.tables[0].rows.length, 600);
});

test("a short wide table reaches the adaptive reader without losing columns", () => {
  const headers = "ABCDEFGH".split("");
  const markdown = `| ${headers.join(" | ")} |\n| ${headers.map(() => "---").join(" | ")} |\n| ${headers.join(" | ")} |`;
  const head = headers.map(value => ({content:[text(value)]}));
  const plan = formatted(planFixture(markdown, {blocks:[{type:"table",head,rows:[head]}]}));
  assert.equal(plan.tables[0].head.length, 8);
  assert.deepEqual(plan.sections[0].document.blocks, [{ type:"custom", name:tableBlockName, data:0 }]);
});

test("a sparse wide table is bounded before both parsers, without stripping surrounding Markdown", () => {
  const columns = 420;
  const table = ["|" + "h|".repeat(columns), "|" + "-|".repeat(columns), ...Array(25).fill("|x|")].join("\r\n");
  const source = "# Intro\r\n\r\n" + table + "\r\n\r\n**After**";
  assert.equal(firstMarkdownFrame(table, 650).plain, true);
  assert.equal(firstMarkdownFrame(source, 300).plain, false, "the bounded prefix can stop before a later unsafe table");
  let parsed = 0;
  const after = paragraph({type:"strong",content:[text("After")]});
  const plan = formatted(planMarkdownPreview(source, input => {
    parsed++;
    assert.ok(!input.includes(table));
    return {blocks:[heading("Intro"), paragraph(text(input.match(/PREVIEWBLOCK\d+X0/)[0])), after]};
  }));
  assert.equal(parsed, 1);
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks), [heading("Intro"), placeholder(0), after]);
  assert.equal(plan.plainBlocks[0].trimEnd(), table);
  const inputs = [];
  assert.deepEqual(planMarkdownPreview(source, input => { inputs.push(input); return {blocks:[]}; }), {kind:"source"});
  assert.equal(inputs.length, 1, "a missing sentinel never reparses the unsafe source");
  assert.notEqual(inputs[0], source);
});

test("table expansion budget covers nested tables, pipe-less rows and the sum of many tables", () => {
  const table = [Array(400).fill("h").join("|"), Array(400).fill("-").join("|"), ...Array(21).fill("x")];
  const quoted = table.map(row => "> " + row).join("\n");
  assert.equal(firstMarkdownFrame(quoted, 650).plain, true);
  assert.equal(firstMarkdownFrame(quoted.replaceAll("\n", "\r"), 650).plain, true);
  assert.equal(firstMarkdownFrame(table.map(row => row === "x" ? "\u00a0" : row).join("\n"), 650).plain, true,
    "Unicode whitespace isn't a Markdown blank line");
  const medium = table.slice(0, 13).join("\n");
  let parsed;
  planMarkdownPreview([medium, medium, medium].join("\n\n"), input => { parsed = input; return {blocks:[]}; });
  assert.equal(parsed.split(medium).length - 1, 1);
  assert.equal(parsed.match(/PREVIEWBLOCK\d+X\d/g).length, 2);
  const ordinary = "| Escaped \\| pipe | B |\n| -- | -- |\n| Fine | 2 |";
  assert.equal(firstMarkdownFrame(ordinary, 650).plain, false);
  assert.equal(firstMarkdownFrame("\`\`\`txt\n" + ordinary + "\n\`\`\`", 650).plain, false);
});

test("a small source cannot expand to a million cells during hydration", () => {
  const table = [Array(950).fill("h").join("|"), Array(950).fill("-").join("|"), ...Array(1200).fill("|x|")].join("\n");
  assert.ok(table.length < 64 * 1024 && table.split("\n").every(line => line.length <= 2048));
  planMarkdownPreview(table, input => {
    assert.match(input.trim(), /^PREVIEWBLOCK\d+X0$/);
    return {blocks:[]};
  });
});

test("pipe-less alignment delimiters identify single-column tables, not Setext headings", () => {
  for (const delimiter of [":--:", ":---", "---:"]) {
    const short = `Header\n${delimiter}\nValue`;
    const cell = value => ({content:[text(value)]});
    const table = {type:"table", head:[cell("Header")], rows:[[cell("Value")]]};
    const plan = formatted(planFixture(short, {blocks:[table]}));
    assert.deepEqual(plan.sections[0].document.blocks, [table]);

    const long = `Header\n${delimiter}\n` + "Value\n".repeat(8192);
    assert.equal(firstMarkdownFrame(long, 650).plain, false, "an on-screen single-column prefix is safe");
    const fallback = formatted(planMarkdownPreview(long, input => {
      assert.match(input.trim(), /^PREVIEWBLOCK\d+X0$/);
      return {blocks:[paragraph(text(input.trim()))]};
    }));
    assert.deepEqual(fallback.sections[0].document.blocks, [placeholder(0)]);
    assert.deepEqual(fallback.plainBlocks, [long]);
  }
  for (const [underline, level] of [["---", 2], ["===", 1]]) {
    const title = heading("Heading | Title", level);
    const source = `Heading | Title\n${underline}\n` + "Prose\n".repeat(8192);
    const plan = formatted(planFixture(source, {blocks:[title]}));
    assert.deepEqual(plan.sections[0].document.blocks, [title]);
  }
});

test("a single-column table shares the cell budget with multi-column tables on both paths", () => {
  const wide = [Array(390).fill("h").join("|"), Array(390).fill("-").join("|"), ...Array(20).fill("x")].join("\n");
  assert.equal(firstMarkdownFrame(wide, 650).plain, false);
  assert.equal(firstMarkdownFrame(wide + "\n\nHeader\n:--:\nValue", 650).plain, false, "8,192 cells fit");
  for (const single of ["Header\n:--:\nValue\nValue", "Header\n:--:\nA|B"]) {
    const source = wide + "\n\n" + single; // 8,190 + 3 cells, including any excess body columns.
    assert.deepEqual(firstMarkdownFrame(source, 650), {text:source, complete:true, plain:true});
    const plan = formatted(planMarkdownPreview(source, input => {
      assert.ok(input.startsWith(wide) && !input.includes(single));
      return {blocks:[paragraph(text(input.match(/PREVIEWBLOCK\d+X0/)[0]))]};
    }));
    assert.deepEqual(plan.plainBlocks, [single]);
  }
});

test("a one-column header does not hide 12,288 body cells from the parser budget", () => {
  const row = Array(768).fill("x").join("|");
  const table = ["Header", ":--:", ...Array(16).fill(row)].join("\n");
  assert.equal(firstMarkdownFrame(table, 650).plain, false, "only the bounded prefix reaches first paint");
  const plan = formatted(planMarkdownPreview(table, input => {
    assert.match(input.trim(), /^PREVIEWBLOCK\d+X0$/);
    return {blocks:[paragraph(text(input.trim()))]};
  }));
  assert.deepEqual(plan.plainBlocks, [table]);
});

test("first paint uses a bounded prefix, then headings get exact virtualized jump targets", () => {
  const headings = [heading("Root"), heading("Nested", 3), heading("A second root"), heading("Leaf", 6)];
  const body = "Example paragraph. ".repeat(10);
  const source = headings.map(h => "#".repeat(h.level) + " " + h.content[0].text + "\n\n" +
    (body + "\n\n").repeat(30)).join("");
  const first = firstMarkdownFrame(source, 450);
  assert.equal(first.complete, false);
  assert.ok(first.text.startsWith("# Root\n") && first.text.endsWith("\n\n") && !first.text.includes("Nested"));
  const blocks = headings.flatMap(h => [h, ...Array.from({length:30}, () => paragraph(text(body)))]);
  let parsed = 0;
  const staged = stageMarkdownPreview(source, input => {
    assert.equal(input, source);
    parsed++;
    return {blocks};
  }, undefined, true);
  assert.equal(parsed, 0, "P0 never invokes the global parser");
  let firstSection, result;
  for (let step = staged.next();; step = staged.next()) {
    if (step.done) { result = formatted(step.value); break; }
    if (step.value) firstSection ??= step.value.section;
  }
  assert.equal(parsed, 1);
  assert.equal(firstSection.document.blocks[0], headings[0]);
  assert.deepEqual(result.outline.map(entry => entry.level), [1, 3, 1, 6]);
  assert.deepEqual(result.outline.map(entry => result.sections[entry.section].document.blocks[0]), headings);
  assert.deepEqual(formatted(planMarkdownPreview(source, () => ({blocks}))).outline, []);
  assert.deepEqual(formatted(planMarkdownPreview(source, () => ({blocks:[headings[0], paragraph(text(body.repeat(50)))]}),
    undefined, true)).outline.map(entry => entry.section), [0]);
});

test("the opening outline estimate is bounded and ignores fenced headings", () => {
  const prefix = "# Intro\n\n~~~md\n# Literal\n~~~\n\nReal title\n---\n\n";
  const headings = openingMarkdownHeadings(prefix + "body\n".repeat(20000) + "# Late");
  assert.deepEqual(headings.map(({label,level}) => [label,level]),[["Intro",1],["Real title",2]]);
});

test("the prefix carries only needed late reference links and footnote definitions", () => {
  const prefix = "# Intro\n\nRead [the docs][docs] and note this[^n].\n\n";
  const suffix = "~~~\n[docs]: https://invalid.example/\n~~~\n\n" + "Off-screen prose.\n\n".repeat(400) +
    "[docs]: https://example.com/\n[^n]: A note\n    with continuation.\n\n[unrelated]: https://example.org/\n";
  const opening = markdownOpeningSource(prefix + suffix,prefix);
  assert.ok(opening.startsWith(prefix));
  assert.match(opening,/\[docs\]: https:\/\/example\.com\//);
  assert.match(opening,/\[\^n\]: A note\n    with continuation\./);
  assert.doesNotMatch(opening,/invalid\.example|Off-screen prose|unrelated/);
});

test("a long code line degrades even in a short document, without touching the prose", () => {
  const code = "中".repeat(2049) + "\n\n";
  const before = paragraph(text("Before."));
  const after = paragraph({ type: "emphasis", content: [text("After.")] });
  const markdown = "Before.\n\n```ts\n" + code + "```\n\n*After.*";
  assert.ok(markdown.length < 4096, "exercise the old small-document fast path");
  const plan = formatted(planMarkdownPreview(markdown, input => {
    assert.ok(!input.includes("中"));
    return { blocks: [before, paragraph(text(input.match(/PREVIEWBLOCK\d+X0/)[0])), after] };
  }));
  assert.deepEqual(plan.sections[0].document.blocks, [before, placeholder(0), after]);
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("use the code as parsed")), code);
});

test("a late Unicode heading and source line survive a large fenced code block", () => {
  const code = "// Generated ASCII header\n".repeat(1536) + "x".repeat(2049) +
    "\n# Not an outline entry\nconst message = '代码😀';\n";
  const before = heading("Generated source");
  const after = heading("中文标题", 2);
  const source = "# Generated source\n\n~~~ts\n" + code + "~~~\n\n## 中文标题\n\n正文\n";
  const plan = formatted(planMarkdownPreview(source, input => {
    assert.ok(!input.includes("Not an outline entry"));
    assert.match(input, /## 中文标题/);
    return {blocks:[before, paragraph(text(input.match(/PREVIEWBLOCK\d+X0/)[0])), after, paragraph(text("正文"))]};
  }, undefined, true, true));
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("use the original code")), code);
  assert.deepEqual(plan.outline.map(entry => entry.label), ["Generated source", "中文标题"]);
  const target = plan.sections[plan.outline[1].section];
  assert.equal(target.document.blocks[0], after);
  assert.equal(target.sourceLine, source.slice(0, source.indexOf("## 中文标题")).split("\n").length - 1);
});

test("a long code block inside a small quote leaves the quote's other content formatted", () => {
  const code = { type: "codeBlock", code: "line\n".repeat(1501) };
  const prose = paragraph({ type: "strong", content: [text("Quote")] });
  const markdown = "> **Quote**\n>\n> ```\n" + "> line\n".repeat(1501) + "> ```";
  const quote = { type: "blockquote", children: [prose, code] };
  const plan = formatted(planFixture(markdown, { blocks: [quote] }));
  assert.deepEqual(plan.sections[0].document.blocks, [{ ...quote, children: [prose, placeholder(0)] }]);
  assert.deepEqual(quote.children, [prose, code], "don't mutate the parsed document");
});

test("ordinary short Markdown is parsed only by the mounted TextView", () => {
  const markdown = "# Short\n\n- [x] Done\n\n> Quote\n\n```\n1 + 2\n```\n\nFootnote[^note]\n\n[^note]: Small note.";
  assert.deepEqual(planMarkdownPreview(markdown, () => assert.fail("do not pre-parse short Markdown")), { kind: "short" });
});

test("740 reading paragraphs stay virtualized, with references and footnotes resolved across sections", () => {
  const markdown = ["# Reading"];
  const blocks = [heading("Reading")];
  const footnoteReference = { type: "footnoteReference", label: "shared", index: 1 };
  for (let i = 0; i < 740; i++) {
    markdown.push(`## Section ${i}`, "A **formatted** paragraph with a [reference][ref][^shared].");
    blocks.push(heading(`Section ${i}`, 2), paragraph(text("A "), { type: "strong", content: [text("formatted")] },
      text(" paragraph with a "), reference, footnoteReference, text(".")));
  }
  const note = { label: "shared", index: 1, children: [paragraph(text("Defined at the end."))] };
  markdown.push("[ref]: https://example.com", "[^shared]: Defined at the end.");
  const plan = formatted(planFixture(markdown.join("\n\n"), { blocks, footnotes: [note] }));
  assert.ok(plan.virtualize);
  assert.ok(plan.sections.length > 1);
  assert.ok(plan.sections.every(({ document }) => document.blocks.length <= sectionSize));
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks), blocks);
  assert.deepEqual(plan.sections[0].document.blocks[2].content.slice(3, 5), [reference, footnoteReference]);
  assert.deepEqual(plan.sections.at(-1).document.footnotes, [note]);
  assert.ok(plan.sections.slice(0, -1).every(section => !section.document.footnotes));
  assert.deepEqual(plan.plainBlocks, []);
});

test("a large task list splits into rich sections without dropping nested items", () => {
  const items = Array.from({ length: 450 }, (_, i) => ({ children: [paragraph(text(`Item ${i}`))] }));
  items[0] = { checked: true, children: [
    paragraph({ type: "strong", content: [text("Parent task")] }),
    { type: "list", items: [{ checked: false, children: [paragraph(reference)] }] },
  ] };
  const markdown = ["- [x] **Parent task**", "  - [ ] [reference][ref]",
    ...items.slice(1).map((_, i) => `- Item ${i + 1}`), "", "[ref]: https://example.com"].join("\n");
  const plan = formatted(planFixture(markdown, { blocks: [{ type: "list", items }] }));
  const fragments = plan.sections.flatMap(section => section.document.blocks);
  assert.ok(plan.virtualize && plan.sections.length > 1);
  assert.ok(fragments.every(block => block.type === "list" && block.items.length > 0));
  assert.deepEqual(fragments.flatMap(block => block.items), items);
  assert.deepEqual(plan.plainBlocks, []);
});

test("split ordered lists continue numbering and replace only a pathological item leaf", () => {
  const start = 17;
  const badIndex = 70;
  const oversized = paragraph(text("x".repeat(50000)));
  const before = paragraph({ type: "strong", content: [text("Before")] });
  const after = paragraph({ type: "emphasis", content: [text("After")] });
  const items = Array.from({ length: 140 }, (_, i) => ({ children: [paragraph(text(`Item ${i}`))] }));
  items[badIndex] = { checked: false, children: [before, oversized, after] };
  const list = { type: "list", ordered: true, start, loose: true, items };
  const markdown = items.map((_, i) => {
    const marker = `${start + i}. `;
    const indent = " ".repeat(marker.length);
    return i === badIndex
      ? `${marker}[ ] **Before**\n\n${indent}${oversized.content[0].text}\n\n${indent}*After*`
      : `${marker}Item ${i}`;
  }).join("\n\n");
  const plan = formatted(planFixture(markdown, { blocks: [list] }));
  const fragments = plan.sections.flatMap(section => section.document.blocks);
  assert.ok(plan.virtualize && plan.sections.length > 1);
  let nextStart = start;
  for (const block of fragments) {
    assert.equal(block.type, "list");
    assert.equal(block.ordered, true);
    assert.equal(block.loose, true);
    assert.equal(block.start, nextStart);
    assert.ok(block.items.length > 0);
    nextStart += block.items.length;
  }
  assert.deepEqual(fragments.flatMap(block => block.items),
    items.with(badIndex, { checked: false, children: [before, placeholder(0), after] }));
  assert.deepEqual(plan.plainBlocks, [[oversized]]);
  assert.deepEqual(items[badIndex].children, [before, oversized, after], "don't mutate the parsed item");
});

test("a large compound blockquote splits by child, retaining the quote and rich content", () => {
  const passages = Array.from({ length: 140 }, (_, i) => `Passage ${i}`);
  const children = [
    ...passages.map(value => paragraph({ type: "emphasis", content: [text(value)] })),
    { type: "list", items: [{ children: [paragraph(reference)] }] },
  ];
  const quote = { type: "blockquote", children };
  const markdown = [...passages.map(value => `> *${value}*`), "> - [reference][ref]"].join("\n>\n") +
    "\n\n[ref]: https://example.com";
  const plan = formatted(planFixture(markdown, { blocks: [quote] }));
  const fragments = plan.sections.flatMap(section => section.document.blocks);
  assert.ok(plan.virtualize && plan.sections.length > 1);
  assert.ok(fragments.every(block => block.type === "blockquote" && block.children.length > 0));
  assert.deepEqual(fragments.flatMap(block => block.children), children);
  assert.deepEqual(plan.plainBlocks, []);
});

test("an oversized footnote child falls back without replacing its siblings or renumbering any note", () => {
  const oversized = paragraph(text("a".repeat(50000)));
  const before = paragraph({ type: "strong", content: [text("Note intro")] });
  const after = paragraph(text("See the "), reference, text("."));
  const longNote = { label: "long", index: 1, children: [before, oversized, after] };
  const smallNotes = Array.from({ length: 97 }, (_, i) => ({
    label: `note${i}`, index: i + 2, children: [paragraph(text(`Small note ${i}.`))],
  }));
  const footnotes = [longNote, ...smallNotes];
  const references = paragraph(...footnotes.map(({ label, index }) => ({ type: "footnoteReference", label, index })));
  const markdown = [footnotes.map(({ label }) => `[^${label}]`).join(""),
    `[^long]: **Note intro**\n\n    ${oversized.content[0].text}\n\n    See the [reference][ref].`,
    ...smallNotes.map(({ label, children }) => `[^${label}]: ${children[0].content[0].text}`),
    "[ref]: https://example.com"].join("\n\n");
  const plan = formatted(planFixture(markdown, { blocks: [references], footnotes }));
  assert.ok(plan.virtualize);
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks), [references]);
  assert.deepEqual(plan.sections.flatMap(section => section.document.footnotes ?? []),
    [{ ...longNote, children: [before, placeholder(0), after] }, ...smallNotes]);
  assert.deepEqual(plan.plainBlocks, [[oversized]]);
  assert.deepEqual(longNote.children, [before, oversized, after], "don't mutate the parsed footnote");
});

test("all oversized blocks or an unavailable parse fall back to the original source", () => {
  const noParse = () => { assert.fail("a dominating block must skip the parser"); };
  for (const raw of [
    "```\n" + "x".repeat(2049) + "\n```",
    "~~~\n" + "line\n".repeat(1501) + "~~~",
    "~~~\n" + ("中".repeat(300) + "\n").repeat(75) + "~~~",
  ]) {
    let attempts = 0;
    assert.deepEqual(planMarkdownPreview(raw, () => { attempts++; noParse(); }), { kind: "source" });
    assert.equal(attempts, 0);
  }
  assert.deepEqual(planMarkdownPreview("prose\n".repeat(750), () => { throw new Error("parse failed"); }), { kind: "source" });
});

test("one heading or paragraph remains formatted beside a dominating fence", () => {
  const code = "line\n".repeat(1502);
  for (const [leadingSource, leadingBlock] of [["# Keep",heading("Keep")], ["**Keep**",paragraph({type:"strong",content:[text("Keep")]})]]) {
    const plan = formatted(planMarkdownPreview(leadingSource + "\n\n```js\n" + code + "```", input => {
      assert.ok(!input.includes(code));
      return { blocks:[leadingBlock,paragraph(text(input.match(/PREVIEWBLOCK\d+X0/)[0]))] };
    }));
    assert.deepEqual(plan.sections.flatMap(section => section.document.blocks), [leadingBlock,placeholder(0)]);
    assert.equal(plainBlockText(plan.plainBlocks,0,() => assert.fail("use the original code")),code);
  }
});

test("a long footnote continues as rich content without duplicating its label", () => {
  const children = Array.from({length:140}, (_, i) => paragraph(text(`Passage ${i}`),reference));
  const note = {label:"long",index:1,children};
  const blocks = [paragraph(text("Note"),{type:"footnoteReference",label:"long",index:1})];
  const source = "Note[^long]\n\n[^long]: " + children.map((_, i) => `Passage ${i} [reference][ref]`).join("\n\n    ") +
    "\n\n[ref]: https://example.com";
  const plan = formatted(planFixture(source,{blocks,footnotes:[note]}));
  const notes = plan.sections.flatMap(section => section.document.footnotes ?? []);
  const continuations = plan.sections.filter(section => section.noteContinuation);
  assert.equal(notes.length,1);
  assert.equal(notes[0].index,1);
  assert.equal(notes[0].label,"long");
  assert.ok(continuations.length > 0);
  assert.deepEqual([...notes[0].children,...continuations.flatMap(section => section.document.blocks)],children);
  assert.deepEqual(plan.plainBlocks,[]);
});

test("an unrecognized sentinel falls back to the full parse", () => {
  const code = "x".repeat(2049);
  const markdown = "Intro\n\nA paragraph.\n\n```\n" + code + "\n```\n\nAfter.";
  const inputs = [];
  const plan = formatted(planMarkdownPreview(markdown, input => {
    inputs.push(input);
    return input === markdown ? { blocks: [paragraph(text("Intro")), { type: "codeBlock", code }] } : { blocks: [] };
  }));
  assert.equal(inputs.length, 2);
  assert.ok(!inputs[0].includes(code));
  assert.equal(inputs[1], markdown);
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("code already parsed")), code);
});

test("an empty serialization is rejected instead of silently hiding an oversized block", () => {
  assert.throws(() => plainBlockText([[{ type: "list", items: [] }]], 0, () => " \n"), /no plain-text representation/);
});

test("outline opens above five jump targets or above three pages with any target", async () => {
  const {autoOpenOutline} = await import("./markdown-preview-plan.ts");
  assert.equal(autoOpenOutline(5,false),false);
  assert.equal(autoOpenOutline(6,false),true);
  assert.equal(autoOpenOutline(1,true),true);
  assert.equal(autoOpenOutline(0,true),false);
});
