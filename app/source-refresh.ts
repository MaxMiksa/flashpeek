import { dirname, join } from "path";
import { boundedJson, onRequestChange, optionalStat } from "./request-files.ts";
import { canReloadDraft, hasUnsavedDraft } from "./preview-interaction.ts";

export type SourceChange = {revision:number; status:"changed" | "unavailable"};
type DraftSnapshot = {value:string; saved:string; pending?:unknown; status:string};

export function sourceChangeReply(value:unknown): SourceChange | undefined {
  const change = value as Partial<SourceChange> | null;
  if (change && Number.isSafeInteger(change.revision) && change.revision! > 0 &&
      (change.status === "changed" || change.status === "unavailable"))
    return {revision:change.revision!, status:change.status};
}

export function sourceRefreshAction(change:SourceChange, draft:DraftSnapshot | undefined, attempted:number) {
  if (draft?.pending) return "wait";
  if (hasUnsavedDraft(draft)) return "protect";
  if (change.status === "unavailable") return "unavailable";
  return attempted === change.revision ? "wait" : "reload";
}

// A newly edited/saved value during staging also vetoes an automatic handoff,
// even if it's clean again by the time the successor is ready.
export function allowSourceReload(draft:DraftSnapshot | undefined, snapshot:DraftSnapshot | undefined,
    value:string | undefined, discard:boolean) {
  return draft === snapshot && (discard ? canReloadDraft(draft, value) :
    !hasUnsavedDraft(draft) && draft?.value === value);
}

export function watchSourceChange(request:string, onCheck:(change:SourceChange | undefined) => void) {
  const path = join(dirname(request), "source-change-result.json");
  let active = true, reading = false, again = false, hinted = false, revision = 0;
  let timer:ReturnType<typeof setTimeout> | undefined;
  const schedule = (delay:number) => { clearTimeout(timer); timer = setTimeout(check, delay); };
  async function check() {
    if (!active) return;
    if (reading) { again = true; return; }
    hinted = false;
    reading = true;
    let change:SourceChange | undefined;
    try {
      if ((await optionalStat(path))?.isFile() && active)
        change = sourceChangeReply(await boundedJson(path, 256, () => active));
    } catch { /* A producer may have just replaced the result. */ }
    finally {
      reading = false;
      if (active) {
        // NSH delivery hints are best effort (including external hosts and
        // isolated windows); the idle fallback reads only one staged marker.
        hinted = again;
        schedule(again ? 120 : 4000);
        again = false;
      }
    }
    if (!active) return;
    if (!change || change.revision <= revision) onCheck(undefined);
    else { revision = change.revision; onCheck(change); }
  }
  const off = onRequestChange(() => {
    if (reading) again = true;
    else if (!hinted) { hinted = true; schedule(120); }
  });
  schedule(120);
  return {check, close() { active = false; clearTimeout(timer); off(); }};
}
