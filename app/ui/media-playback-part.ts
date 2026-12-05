import { lstat } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { isPlayback, type Playback } from "../preview-content.ts";
import { mediaPlaybackCurrent, requestSessionPart } from "../session-parts.ts";

const streamUrl = /^http:\/\/127\.0\.0\.1:([1-9][0-9]{0,4})\/flashpeek-media\/[0-9a-f]{64}\/(media\.[a-z0-9]+)$/;

export async function playbackPartUrl(request:string, media:Playback, size:number, reply:unknown, live:() => boolean) {
  if (!live() || !isPlayback(media,size) || !reply || typeof reply !== "object" || Array.isArray(reply))
    throw Error("Invalid playback part");
  const keys = Object.keys(reply);
  if (keys.length !== 1) throw Error("Invalid playback part");
  if (keys[0] === "url" && "url" in reply && typeof reply.url === "string") {
    // Validate the original spelling without URL normalization and pin the
    // extension to the allowlisted basename derived from the request.
    const match = streamUrl.exec(reply.url);
    if (match && match[0] === reply.url && Number(match[1]) <= 65535 && match[2] === media.asset) return reply.url;
  }
  if (keys[0] !== "asset" || !("asset" in reply) || reply.asset !== media.asset) throw Error("Invalid playback part");

  // Older brokers acknowledge a complete staged copy instead of a stream.
  const path = join(dirname(request), media.asset);
  const info = await lstat(path);
  if (!live() || !info.isFile() || info.size !== size) throw Error("Invalid playback copy");
  return pathToFileURL(path).href;
}

export async function requestPlaybackSource(request:string, media:Playback, size:number, live:() => boolean) {
  const current = mediaPlaybackCurrent(request);
  const reply = await requestSessionPart(request,"media-playback",0);
  return playbackPartUrl(request,media,size,reply,() => live() && current());
}
