import assert from "node:assert/strict";
import test from "node:test";
import { graphvizSource, parseGraphviz } from "./graphviz.ts";

const syntax = { ok: false, reason: "syntax" };
const limit = { ok: false, reason: "limit" };
const digraph = body => parseGraphviz("digraph {" + body + "}");

test("DOT tokens use editor UTF-16 positions, ignore fake syntax in comments and respect display limits", () => {
  const raw = 'digraph {\r\n  "😀" -> 2 // fake ->\r\n}';
  const {body,graphviz} = graphvizSource(raw,Buffer.byteLength(raw),false);
  const lines = body.split("\n");
  assert.deepEqual(graphviz.decorations.map(({token,range:{start,end}}) =>
    [token,lines[start.line].slice(start.column,end.column)]),
    [["keyword","digraph"],["string",'"😀"'],["keyword","->"],["number","2"],["comment","// fake ->"]]);
  const excessive = graphvizSource("graph{} //" + "文".repeat(23000),5,false);
  assert.deepEqual(excessive.graphviz,{summary:limit,decorations:[]});
  assert.ok(excessive.body.length <= 4096);
  const overLines = graphvizSource("graph{}" + "\n".repeat(1500),1507,false);
  assert.equal(overLines.body.split("\n").length,60);
  assert.equal(overLines.graphviz.summary.reason,"limit");
});

test("empty graphs, optional names, keyword case and isolated nodes", () => {
  assert.deepEqual(parseGraphviz('StRiCt GrApH "my graph" {}'), {
    ok: true, directed: false, strict: true, nodeCount: 0, edgeCount: 0, relations: [],
  });
  assert.deepEqual(digraph('Start; "Start"; start; -1.5; ".2"; .2; 目标; "graph"'), {
    ok: true, directed: true, strict: false, nodeCount: 6, edgeCount: 0, relations: [],
  });
});

test("comments, quoted punctuation, escaped quotes, continuations, ports and chains", () => {
  const source = '#line 1\r\nDiGraph G { a:p:n /* -> unused */ -> "x//y":sw -> "say \\"hi\\"" // next\r\n'
    + '"long\\\r\nname" -> a; longname; }';
  assert.deepEqual(parseGraphviz(source), {
    ok: true, directed: true, strict: false, nodeCount: 4, edgeCount: 3,
    relations: ['a → x//y', 'x//y → say "hi"', 'longname → a'],
  });
});

test("strict edges coalesce by node identity, not port, orientation display or label", () => {
  assert.deepEqual(parseGraphviz("strict graph { b--a; a:p--b:q; b--b--b }"), {
    ok: true, directed: false, strict: true, nodeCount: 2, edgeCount: 2,
    relations: ["b — a", "b — b"],
  });
  assert.deepEqual(parseGraphviz("strict digraph {a->b->a->b}").relations, ["a → b", "b → a"]);
  assert.deepEqual(digraph("a->a->a").relations, ["a → a", "a → a"]);
});

test("assignments and repeated attribute lists are inert, including resource references", () => {
  assert.deepEqual(digraph(`
    stylesheet="https://invalid.example/style.css";
    graph [URL="javascript:alert(1)"]
    node [image="file:///private.txt", shapefile="remote.svg";]
    edge [href="https://invalid.example/" tooltip="} sneaky -> node {"]
    __proto__ [label="<img src=x onerror=alert(1)>"][];
    __proto__ -> constructor [imagepath="//host/share"][label="changed"];
  `), {
    ok: true, directed: true, strict: false, nodeCount: 2, edgeCount: 1,
    relations: ["__proto__ → constructor"],
  });
});

test("rejects malformed or unsupported input without returning a partial graph", () => {
  for (const input of ["", "{}", "digraph G", "digraph {", "digraph {} {}", "graph {a->b}",
    "digraph {a--b}", "graph {a--}", "graph {a::s}", "graph {graph}", "graph {a=node}",
    "graph {a[x=y}", "graph {a[x]}", "graph {a=}", "graph {a/*}", 'graph {"a}',
    "graph {subgraph cluster { a }}", "graph {a--{b c}}", "graph {a[label=<<B>x</B>>]}",
    'graph {"x"+"y"}', "graph {a} trailing", "graph {a} /*"]) {
    assert.deepEqual(parseGraphviz(input), syntax, input);
  }
});

test("caps the sample at eight short single-line relations without shortening identity", () => {
  const prefix = "a".repeat(30) + "😀".repeat(5);
  const result = digraph(Array.from({ length: 10 }, (_, i) => `"${prefix}${i}" -> "b\n\u202e${i}"`).join(";"));
  assert.equal(result.nodeCount, 20);
  assert.equal(result.edgeCount, 10);
  assert.deepEqual(result.relations, Array.from({ length: 8 }, (_, i) => "a".repeat(30) + "… → b " + i));
});

test("source budget counts UTF-16 code units, including comments", () => {
  const full = "graph{}// " + "😀".repeat((65536 - 10) / 2);
  assert.equal(full.length, 65536);
  assert.equal(parseGraphviz(full).ok, true);
  assert.deepEqual(parseGraphviz(full + "x"), limit);
});

test("physical line budget includes blank lines, comments and quoted strings", () => {
  for (const newline of ["\n", "\r", "\r\n", "\u2028", "\u2029"]) {
    const full = 'graph { "a' + newline.repeat(1498) + 'b" } //' + newline;
    assert.equal(parseGraphviz(full).ok, true);
    assert.deepEqual(parseGraphviz(full + newline), limit);
  }
});

test("256 distinct nodes including implicit endpoints; redeclarations do not count", () => {
  const names = Array.from({ length: 256 }, (_, i) => "n" + i).join(" ");
  assert.equal(digraph(names + "; n0->n255").nodeCount, 256);
  assert.deepEqual(digraph(names + "; n255->new"), limit);
});

test("512 edge occurrences including chain segments and strict duplicates", () => {
  const chain = "a" + "->a".repeat(512);
  assert.equal(digraph(chain).edgeCount, 512);
  assert.deepEqual(digraph(chain + "->a"), limit);
  assert.equal(parseGraphviz("strict digraph {" + chain + "}").edgeCount, 1);
  assert.deepEqual(parseGraphviz("strict digraph {" + chain + "->a}"), limit);
});
