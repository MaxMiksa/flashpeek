export function requireCurrent(current:() => boolean) {
  if (!current()) throw Error("Request closed");
}

// Library/runtime filesystem calls cannot be cancelled once dispatched. Bound
// each wave so a superseded 256-slide request doesn't queue 256 native stats.
export async function checkAssets<T,R>(assets:T[],current:() => boolean,check:(asset:T) => Promise<R>) {
  const checked:R[] = [];
  for (let at = 0; at < assets.length; at += 12) {
    requireCurrent(current);
    checked.push(...await Promise.all(assets.slice(at,at + 12).map(check)));
  }
  requireCurrent(current);
  return checked;
}
