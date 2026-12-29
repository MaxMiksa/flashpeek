import { lstat } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { isPlayback, type Playback } from "../preview-content.ts";
import { hasSessionParts, requestSessionPart } from "../session-parts.ts";

// The reply is an acknowledgement of a specific allowlisted, broker-pinned
// local file, never a URL or path chosen by a producer.
export async function playbackPartUrl(request:string, media:Playback, size:number, reply:unknown, live:() => boolean) {
  if (!live() || !isPlayback(media,size) || !reply || typeof reply !== "object" ||
      Object.keys(reply).length !== 1 || !("asset" in reply) || reply.asset !== media.asset)
    throw Error("Invalid playback part");
  const path = join(dirname(request), media.asset);
  const info = await lstat(path);
  if (!live() || !info.isFile() || info.size !== size) throw Error("Invalid playback copy");
  return pathToFileURL(path).href;
}

export async function requestPlaybackSource(request:string, media:Playback, size:number, live:() => boolean) {
  const reply = await requestSessionPart(request,"media-playback",0);
  return playbackPartUrl(request,media,size,reply,() => live() && hasSessionParts(request));
}
