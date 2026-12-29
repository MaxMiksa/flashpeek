import assert from "node:assert/strict";
import { registerHooks } from "node:module";
import test from "node:test";
import { activeMarkdownSection, buildMarkdownOutline, continuingGuideDepths, markdownAtMeasuredEnd, markdownReadingEdge, outlineFollowPosition,
  outlineIndexAt, visibleOutlineRows } from "./markdown-outline-tree.ts";

const layoutUrl = new URL("./preview-layout.ts", import.meta.url);
const hooks = registerHooks({
  resolve(specifier, context, nextResolve) {
    const local = context.parentURL === layoutUrl.href && ["./markdown-table", "./ui/preview-theme"].includes(specifier);
    return nextResolve(local ? specifier + ".ts" : specifier,context);
  },
});
const { markdownOutlineWidth } = await import(layoutUrl.href);
hooks.deregister();

test("the outline connects real parents across skipped levels and folds only their descendants", () => {
  const rows = buildMarkdownOutline([3,5,6,4,6,2,4].map((level,index) => ({level,section:index*3,label:"Repeated"})));
  assert.deepEqual(rows.map(row => row.depth), [0,1,2,1,2,0,1]);
  assert.deepEqual(rows.map(row => row.parent?.section), [undefined,0,3,0,9,undefined,15]);
  assert.deepEqual(rows.map(row => row.hasChildren), [true,true,false,true,false,true,false]);
  assert.deepEqual(rows.map(row => row.lastSibling), [true,false,true,true,true,true,true]);
  assert.deepEqual(continuingGuideDepths(rows[2]), [0]);
  assert.deepEqual(continuingGuideDepths(rows[4]), []);
  const sections = (collapsed) => visibleOutlineRows(rows,new Set(collapsed)).map(row => row.section);
  assert.deepEqual(sections([3]), [0,3,9,12,15,18]);
  assert.deepEqual(sections([0,3]), [0,15,18]);
  assert.deepEqual(sections([]), [0,3,6,9,12,15,18]);
});

test("outline width uses the widest title plus its own indentation, bounded by 196 and 294", () => {
  const latin = "A moderately wide section title";
  const width = (entries) => markdownOutlineWidth(buildMarkdownOutline(entries.map(([label,level],section) => ({label,level,section}))));
  assert.equal(width([]),196);
  assert.equal(width([["Intro",1]]),196);
  const root = width([[latin,1]]);
  assert.ok(root > 196 && root < 294);
  assert.equal(width([["Intro",1],[latin,5]]),root + 16);
  assert.equal(width([[latin,1],["X",2],["Y",4]]),root);
  assert.ok(width([["目录".repeat(8),1]]) > width([["ii".repeat(8),1]]));
  assert.equal(width([["超长标题".repeat(20),1]]),294);
});

test("reading edge follows measured sections and waits until the heading's inset has passed", () => {
  const outline = [1,3,6].map(section => ({section,level:1,label:String(section)}));
  const heights = [80,24,35,120,60,40,90];
  const pick = (index,offset,edge,entries = outline) =>
    activeMarkdownSection(entries,{index,offset},edge,heights.length,i => heights[i],i => i ? 10 : 0);
  assert.equal(pick(0,-72,44),undefined);
  assert.equal(pick(0,-72,44,[{section:0,level:1,label:"Opening"},...outline]),0);
  assert.equal(pick(0,70,19),undefined);
  assert.equal(pick(0,70,20),1);
  assert.equal(pick(1,12,56),1);
  assert.equal(pick(1,12,57),3);
  assert.equal(pick(5,22,30),6);
});

test("reading line is inside the unobscured viewport and adapts to height and chrome", () => {
  assert.equal(markdownReadingEdge(44,444),144);
  assert.equal(markdownReadingEdge(44,244),94);
  assert.equal(markdownReadingEdge(0,400),100);
  assert.equal(markdownReadingEdge(44,0),44);
  assert.equal(markdownReadingEdge(44,30),44);
});

test("heading switches at the reading line in both scroll directions", () => {
  const outline = [0,1,2].map(section => ({section,level:1,label:String(section)}));
  const heights = [500,40,300];
  const pick = (offset) => activeMarkdownSection(outline,{index:0,offset},100,3,i => heights[i],i => i ? 10 : 0);
  // Next heading appears below the top while the previous section is still visible.
  assert.equal(pick(409),0);
  assert.equal(pick(410),1);
  assert.equal(pick(449),1);
  assert.equal(pick(450),2);
  assert.equal(pick(449),1); // scrolling back up immediately restores the previous title
  assert.equal(pick(409),0);
});

test("the measured end must meet the viewport edge after actual scroll movement", () => {
  assert.equal(markdownAtMeasuredEnd({index:3,offset:20},82,380,380),true);
  assert.equal(markdownAtMeasuredEnd({index:3,offset:20},82,381,380),true);
  assert.equal(markdownAtMeasuredEnd({index:3,offset:20},82,382,380),false);
  assert.equal(markdownAtMeasuredEnd({index:3,offset:20},82,377,380),false);
  assert.equal(markdownAtMeasuredEnd({index:0,offset:-82},82,380,380),false);
  assert.equal(markdownAtMeasuredEnd({index:0,offset:-70},82,380,380),true);
});

test("follow selects the closest visible ancestor and only scrolls a clipped row", () => {
  const tree = buildMarkdownOutline([1,2,3,1].map((level,section) => ({level,section,label:String(section)})));
  const shown = (section,collapsed) => {
    const rows = visibleOutlineRows(tree,new Set(collapsed));
    return rows[outlineIndexAt(rows,section)]?.section;
  };
  assert.equal(shown(2,[]),2);
  assert.equal(shown(2,[1]),1);
  assert.equal(shown(2,[0,1]),0);
  assert.equal(shown(3,[0,1]),3);
  assert.equal(outlineFollowPosition(8,{index:9,offset:10},100,30),0);
  assert.equal(outlineFollowPosition(9,{index:9,offset:10},100,30),0);
  assert.equal(outlineFollowPosition(11,{index:9,offset:10},100,30),undefined);
  assert.equal(outlineFollowPosition(12,{index:9,offset:10},100,30),1);
});
