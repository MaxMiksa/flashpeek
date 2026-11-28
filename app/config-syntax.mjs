import { parseJsonc, parseToml, parseYaml } from "./config-parsers.mjs";

// Keep the Windows shortcut's config checks aligned with Better-Codex's workspace viewer.
export function validConfig(ext, body) {
  try {
    switch (ext) {
      case "json": JSON.parse(body); return true;
      case "jsonc": {
        const errors = [];
        parseJsonc(body, errors, { allowTrailingComma: true });
        return errors.length === 0;
      }
      case "yaml":
      case "yml": return parseYaml(body).every(doc => !doc.errors.length);
      case "toml": parseToml(body); return true;
      case "ini": return body.split("\n").every(line => {
        line = line.trim();
        if (!line || line[0] === ";" || line[0] === "#") return true;
        return line[0] === "[" ? /^\[[^\[\]]+\]\s*(?:[;#].*)?$/.test(line) : line.search(/[=:]/) > 0;
      });
      default: return true;
    }
  } catch { return false; }
}
