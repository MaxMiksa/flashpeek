import assert from "node:assert/strict";
import { registerHooks } from "node:module";
import { test } from "node:test";

// Node's TS stripping needs an extension; NSH's TS imports are extensionless.
const planUrl = new URL("./markdown-preview-plan.ts", import.meta.url);
const hooks = registerHooks({
  resolve(specifier, context, nextResolve) {
    const budgetImport = context.parentURL === planUrl.href && specifier === "./load-budget";
    return nextResolve(budgetImport ? "./load-budget.ts" : specifier, context);
  },
});
const { planMarkdownPreview, plainBlockName, plainBlockText, sectionSize } = await import(planUrl.href);
hooks.deregister();

const text = text => ({ type: "text", text });
const paragraph = (...content) => ({ type: "paragraph", content });
const heading = (title, level = 1) => ({ type: "heading", level, content: [text(title)] });
const reference = { type: "link", url: "https://example.com", content: [text("reference")] };
const placeholder = data => ({ type: "custom", name: plainBlockName, data });
const formatted = plan => {
  assert.equal(plan.kind, "formatted");
  return plan;
};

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

test("a 600-row table degrades without losing surrounding formatting or a resolved reference", () => {
  const rows = Array.from({ length: 600 }, (_, i) => [String(i), "内容"]);
  const table = ["| Row | Content |", "| --- | --- |", ...rows.map(row => `| ${row.join(" | ")} |`)].join("\r\n");
  const intro = paragraph(text("Regular "), { type: "strong", content: [text("paragraph")] });
  const outro = paragraph(text("After the table, see the "), reference, text("."));
  const markdown = [
    "# Document", "", "Regular **paragraph**", "", table, "",
    "After the table, see the [reference][ref].", "", "[ref]: https://example.com",
  ].join("\r\n");
  const seen = [];
  const plan = formatted(planMarkdownPreview(markdown, (input, options) => {
    seen.push(input);
    assert.deepEqual(options, { html: false, images: false });
    assert.ok(!input.includes("| Row") && input.includes("[ref]: https://example.com"));
    return { blocks: [heading("Document"), intro, paragraph(text(input.match(/BCPREVIEWBLOCK\d+X0/)[0])), outro] };
  }));
  assert.equal(seen.length, 1);
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks),
    [heading("Document"), intro, placeholder(0), outro]);
  assert.equal(plan.plainBlocks.length, 1);
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("no AST serialization")), table + "\r\n");
});

test("a long code line degrades even in a short document, without touching the prose", () => {
  const code = "中".repeat(2049) + "\n\n";
  const before = paragraph(text("Before."));
  const after = paragraph({ type: "emphasis", content: [text("After.")] });
  const markdown = "Before.\n\n```ts\n" + code + "```\n\n*After.*";
  assert.ok(markdown.length < 4096, "exercise the old small-document fast path");
  const plan = formatted(planMarkdownPreview(markdown, input => {
    assert.ok(!input.includes("中"));
    return { blocks: [before, paragraph(text(input.match(/BCPREVIEWBLOCK\d+X0/)[0])), after] };
  }));
  assert.deepEqual(plan.sections[0].document.blocks, [before, placeholder(0), after]);
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("use the code as parsed")), code);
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

test("a large list and footnote degrade independently and short footnotes retain their numbering", () => {
  const items = Array.from({ length: 450 }, (_, i) => ({ children: [paragraph(text(`Item ${i}`))] }));
  const list = { type: "list", items };
  const longNote = { label: "long", index: 1, children: [paragraph(text("a".repeat(50000)))] };
  const smallNotes = Array.from({ length: 97 }, (_, i) => ({
    label: `note${i}`, index: i + 2, children: [paragraph(text(`Small note ${i}.`))],
  }));
  const footnotes = [longNote, ...smallNotes];
  const references = paragraph(...footnotes.map(({ label, index }) => ({ type: "footnoteReference", label, index })));
  const markdown = footnotes.map(({ label }) => `[^${label}]`).join("") + "\n\n" +
    items.map(item => "- " + item.children[0].content[0].text).join("\n") + "\n\n" +
    footnotes.map(({ label, children }) => `[^${label}]: ${children[0].content[0].text}`).join("\n\n");
  const plan = formatted(planFixture(markdown, { blocks: [references, list], footnotes }));
  assert.ok(plan.virtualize);
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks), [references, placeholder(0)]);
  assert.deepEqual(plan.sections.flatMap(section => section.document.footnotes ?? []),
    [{ ...longNote, children: [placeholder(1)] }, ...smallNotes]);
  assert.deepEqual(plan.plainBlocks, [[list], longNote.children]);
});

test("all oversized blocks or an unavailable parse fall back to the original source", () => {
  const noParse = () => { assert.fail("a dominating block must skip the parser"); };
  for (const raw of [
    "```\n" + "x".repeat(2049) + "\n```",
    "~~~\n" + "line\n".repeat(1501) + "~~~",
    "~~~\n" + ("中".repeat(300) + "\n").repeat(75) + "~~~",
    "| Row |\n| --- |\n" + "| value |\n".repeat(120),
  ]) {
    let attempts = 0;
    assert.deepEqual(planMarkdownPreview(raw, () => { attempts++; noParse(); }), { kind: "source" });
    assert.equal(attempts, 0);
  }
  assert.deepEqual(planMarkdownPreview("prose\n".repeat(750), () => { throw new Error("parse failed"); }), { kind: "source" });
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
