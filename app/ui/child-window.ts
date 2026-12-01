import { requestOperation } from "../request-files";

export type ChildTarget = {index:number; name:string} | {href:string};
let revision = 0;

// This click mailbox never replaces the parent request or shell-opens a path.
export async function openChildWindow(request:string, target:ChildTarget, current:() => boolean) {
  const id = ++revision;
  return requestOperation(request,"child-open",{revision:id,...target},value => {
    const reply = value as {revision?:unknown; status?:unknown; runnerPid?:unknown} | null;
    if (reply?.revision !== id) return null;
    if (reply.status !== "opened") throw Error("Child preview unavailable");
    return typeof reply.runnerPid === "number" && Number.isSafeInteger(reply.runnerPid) &&
      reply.runnerPid > 0 && reply.runnerPid < 0xffffffff ? reply.runnerPid : 0;
  },current);
}
