export type SqliteCell = string | number | null;
export type SqliteTable = {
  columns: {name:string; type:string}[];
  rows: SqliteCell[][];
  rowsLimited: boolean;
  columnsLimited: boolean;
};
export type SqlitePreview = {tables:string[]; tablesLimited:boolean; first:SqliteTable | null};

function record(v: unknown): v is Record<string, unknown> {
  return v !== null && typeof v === "object" && !Array.isArray(v);
}
function short(v: unknown, max: number): v is string {
  return typeof v === "string" && v.length <= max;
}
export function isSqliteTable(v: unknown): v is SqliteTable {
  return record(v) && typeof v.rowsLimited === "boolean" && typeof v.columnsLimited === "boolean" &&
    Array.isArray(v.columns) && v.columns.length >= 1 && v.columns.length <= 16 &&
    v.columns.every(col => record(col) && short(col.name, 120) && short(col.type, 120)) &&
    Array.isArray(v.rows) && v.rows.length <= 200 &&
    v.rows.every(row => Array.isArray(row) && row.length === (v.columns as unknown[]).length &&
      row.every(cell => cell === null || short(cell, 96) ||
        typeof cell === "number" && Number.isSafeInteger(cell) && cell >= 0));
}
export function isSqlitePreview(v: unknown): v is SqlitePreview {
  return record(v) && typeof v.tablesLimited === "boolean" && Array.isArray(v.tables) && v.tables.length <= 128 &&
    v.tables.every(name => short(name, 120)) && (v.tables.length ? isSqliteTable(v.first) : v.first === null);
}

// Keep untrusted payload values on one line and neutralize invisible bidi overrides.
export function sqliteLabel(value: string) {
  return value.replace(/[\u0000-\u001f\u007f-\u009f\u061c\u200e\u200f\u2028-\u202e\u2066-\u2069]/g, "\ufffd");
}
export function sqliteCellLabel(cell: SqliteCell, zh: boolean) {
  if (cell === null) return "NULL";
  if (typeof cell === "number") return `BLOB · ${cell.toLocaleString(zh ? "zh-CN" : "en")}${zh ? " 字节" : " bytes"}`;
  return sqliteLabel(cell);
}
