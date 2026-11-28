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
  const columns = row => row.map(value => ({ content: [text(value)] }));
  const table = { type: "table", head: columns(["Row", "Content"]), rows: rows.map(columns) };
  const intro = paragraph(text("Regular "), { type: "strong", content: [text("paragraph")] });
  const outro = paragraph(text("After the table, see the "), reference, text("."));
  const markdown = [
    "# Document", "", "Regular **paragraph**", "", "| Row | Content |", "| --- | --- |",
    ...rows.map(row => `| ${row.join(" | ")} |`), "",
    "After the table, see the [reference][ref].", "", "[ref]: https://example.com",
  ].join("\r\n");
  const plan = formatted(planFixture(markdown, { blocks: [heading("Document"), intro, table, outro] }));
  assert.deepEqual(plan.sections.flatMap(section => section.document.blocks),
    [heading("Document"), intro, placeholder(0), outro]);
  assert.equal(plan.plainBlocks.length, 1);
  assert.equal(plan.plainBlocks[0][0], table, "defer serialization until the block is shown");

  const plain = plainBlockText(plan.plainBlocks, 0, document => {
    assert.deepEqual(document, { blocks: [table] }, "serialize the table, not the whole document");
    return [table.head, ...table.rows].map(row => row.map(cell => cell.content[0].text).join("\t")).join("\n");
  });
  assert.equal(plain.split("\n").length, 601);
  assert.ok(plain.endsWith("599\t内容"));
  assert.equal(plainBlockText(plan.plainBlocks, 0, () => assert.fail("do not reserialize a recycled cell")), plain);
  assert.equal(plan.plainBlocks[0], plain, "discard the oversized AST once its text is cached");
});

test("a long code line degrades even in a short document, without touching the prose", () => {
  const code = "中".repeat(2049) + "\n\n";
  const before = paragraph(text("Before."));
  const after = paragraph({ type: "emphasis", content: [text("After.")] });
  const fence = { type: "codeBlock", language: "ts", code };
  const markdown = "Before.\n\n```ts\n" + code + "```\n\n*After.*";
  assert.ok(markdown.length < 4096, "exercise the old small-document fast path");
  const plan = formatted(planFixture(markdown, { blocks: [before, fence, after] }));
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

test("an ordinary short Markdown stays in one formatted document", () => {
  const note = { label: "note", index: 1, children: [paragraph(text("Small note."))] };
  const blocks = [
    heading("Short"),
    { type: "list", items: [{ checked: true, children: [paragraph(text("Done"))] }] },
    { type: "blockquote", children: [paragraph(text("Quote"))] },
    { type: "codeBlock", code: "1 + 2\n" },
    paragraph(text("Footnote"), { type: "footnoteReference", label: "note", index: 1 }),
  ];
  const markdown = "# Short\n\n- [x] Done\n\n> Quote\n\n```\n1 + 2\n```\n\nFootnote[^note]\n\n[^note]: Small note.";
  const document = { blocks, footnotes: [note] };
  const plan = formatted(planFixture(markdown, document));
  assert.equal(plan.virtualize, false);
  assert.deepEqual(plan.sections, [{ document, inset: 0 }]);
  assert.deepEqual(plan.plainBlocks, []);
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
  const code = "x".repeat(2049);
  assert.deepEqual(planFixture("```\n" + code + "\n```", { blocks: [{ type: "codeBlock", code }] }), { kind: "source" });
  assert.deepEqual(planMarkdownPreview("# Heading", () => { throw new Error("parse failed"); }), { kind: "source" });
});

test("an empty serialization is rejected instead of silently hiding an oversized block", () => {
  assert.throws(() => plainBlockText([[{ type: "list", items: [] }]], 0, () => " \n"), /no plain-text representation/);
});
