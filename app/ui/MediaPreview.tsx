import { AudioPlayer, Image, Text, Video, View, effect, keymap, signal } from "nsh";
import type { VideoRef } from "nsh/types";
import { videoSeekTarget } from "../preview-interaction";
import { Slider } from "nsh/base";
import { adjacentFrame, byteLabel, control, mediaTime, parseVideoFrame, transport, validPixels,
  type Playback, type TransportEvent, type VideoFrame } from "../preview-content";
import { lstat } from "fs/promises";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { requestOperation } from "../request-files";
import { cancelSessionPart } from "../session-parts";
import { requestPlaybackSource } from "./media-playback-part";
import { visualCompensation, type VisualZoom } from "../preview-zoom";
import { noticeReason } from "../preview-notice";
import { ChromeTextButton, ChromeButton, Icon, PreviewStatus } from "./PreviewChrome";
import { chrome, radius, space, type } from "./preview-theme";
import { palette } from "./preview-colors";

export type MediaViewPosition = {time:number; volume:number; muted:boolean};

function PlayerSlider(props: {label: string; value: number; max: number; step: number; disabled: boolean;
  onChange: (value: number) => void; onEnd?: (value: number) => void}) {
  return <Slider accessibilityLabel={props.label} value={props.value} min={0} max={props.max} step={props.step}
    disabled={props.disabled} class="justify-center px-1.5" style={{height:26}} disabledStyle={{opacity:0.45}}
    trackStyle={{height:24,justifyContent:"center"}} indicatorStyle={{height:4,backgroundColor:palette.inputEdge,borderRadius:radius.control}}
    rangeStyle={{backgroundColor:palette.progress,borderRadius:radius.control}}
    thumbClass="focus-visible:ring-2" thumbStyle={{width:12,height:12,borderRadius:radius.control,backgroundColor:palette.fg}}
    onChange={({value}) => { if (typeof value === "number") props.onChange(value); }}
    onChangeEnd={({value}) => { if (typeof value === "number") props.onEnd?.(value); }}/>;
}

export function MediaPreview(props: {headerInset?:number; media: Playback; src?: string; playbackPending?:true; name: string; size: number; zh: boolean;
  request:string; frameEnabled?:true; visualZoom:VisualZoom; scale:number; keyboard:() => boolean; onFeedback:(label:string) => void;
  initialPosition?:MediaViewPosition; onPosition?:(read:() => MediaViewPosition) => void;
  onCoverReady?:() => void;
  onActionFocus: (focused: boolean) => void; onSpace: (toggle: (() => void) | undefined) => void}) {
  const base = transport(props.media.durationMs / 1000), resume = props.initialPosition;
  const initial = resume ? {...base,time:Math.min(base.duration,resume.time),volume:resume.volume,muted:resume.muted} : base;
  const state = signal(initial);
  props.onPosition?.(() => {
    const {time,volume,muted} = state();
    return {time,volume,muted};
  });
  const initialCover = props.media.cover === true;
  const source = signal(props.src);
  const pending = props.playbackPending === true;
  const ready = signal(initialCover && !pending), failed = signal(false), nativeVideo = signal(!initialCover);
  const frame = signal<VideoFrame | undefined>(undefined), busy = signal(false);
  const seekFrame = signal<VideoFrame | undefined>(undefined);
  const visibleFrame = () => frame() ?? seekFrame();
  const viewport = signal({width:0,height:0});
  const zoomedFit = () => visualCompensation(viewport(),props.media,props.visualZoom);
  let revision = 0, playIntent = 0;
  const zh = props.zh, isVideo = props.media.kind === "video";
  let audio: AudioPlayer | undefined, video: VideoRef | undefined, live = true;
  let unsub: (() => void)[] = [];
  let pendingSeek = initial.time || undefined, engineLoaded = false;
  let pendingSeekFrame: {positionMs:number; intent:number} | undefined;
  let timer = initialCover || pending ? undefined : setTimeout(fail, isVideo ? 5000 : 1800);
  function startVideo() {
    if (source() && !nativeVideo()) {
      timer = setTimeout(fail,5000);
      nativeVideo.set(true);
    }
  }

  function dispatch(event: TransportEvent) {
    const next = control(state(), event);
    state.set(next);
    return next;
  }
  function disposeAudio() {
    if (!audio) return;
    const player = audio;
    audio = undefined;
    for (const stop of unsub) stop();
    unsub = [];
    player.dispose();
  }
  function fail() {
    if (!live) return;
    if (pending) cancelSessionPart(props.request,"media-playback");
    clearTimeout(timer);
    disposeAudio();
    failed.set(true); // Unmounts the native video view and shuts its engine down.
    if (initialCover) requestAnimationFrame(() => { if (live) props.onCoverReady?.(); });
    playIntent++;
    props.onActionFocus(false);
  }
  function loaded(duration: number) {
    if (!live || failed()) return;
    clearTimeout(timer);
    engineLoaded = true;
    dispatch({type:"duration",value:duration});
    ready.set(true);
    if (initialCover) props.onCoverReady?.();
    if (pendingSeek !== undefined) {
      const target = pendingSeek;
      pendingSeek = undefined;
      try {
        const time = dispatch({type:"seek",value:target}).time;
        if (isVideo) video?.seek(time);
        else audio?.seek(time);
      } catch { fail(); }
    }
  }
  function progress(currentTime: number, duration: number) {
    if (!live || failed() || !state().playing) return;
    if (state().duration !== duration) dispatch({type:"duration",value:duration});
    dispatch({type:"progress",value:currentTime});
  }
  function ended() { if (live && !failed()) dispatch({type:"ended"}); }
  function seek(seconds: number, stepped?:VideoFrame, preview = true) {
    if (!live || !ready() || !Number.isFinite(seconds)) return;
    playIntent++;
    pendingSeekFrame = undefined;
    seekFrame.set(undefined);
    frame.set(stepped);
    const next = dispatch({type:"seek",value:seconds});
    try {
      if (isVideo && !engineLoaded) { pendingSeek = next.time; if (!stepped) startVideo(); }
      else if (isVideo) video?.seek(next.time);
      else audio?.seek(next.time);
    }
    catch { fail(); return; }
    if (preview && frameEnabled && !stepped && !next.playing) {
      // The Windows player seeks while paused but may not repaint until Play.
      // Use the existing exact-frame lane for pixels, not a brief autoplay.
      pendingSeekFrame = {positionMs:currentMs(), intent:playIntent};
      void paintPausedSeek();
    }
  }
  function togglePlay() {
    if (!live || !ready() || failed()) return;
    const replay = state().ended;
    if (replay) seek(0, undefined, false);
    playIntent++;
    pendingSeekFrame = undefined;
    seekFrame.set(undefined);
    frame.set(undefined);
    const next = dispatch({type:"toggle"});
    if (isVideo && next.playing) startVideo();
    try {
      if (next.playing) void audio?.play().catch(() => { if (live && state().playing) fail(); });
      else audio?.pause();
    } catch { fail(); }
  }

  const frameEnabled = isVideo && props.frameEnabled === true;
  const canStep = () => frameEnabled && ready() && !failed() && !state().playing && !busy() && state().scrubbing === null;
  const durationMs = props.media.durationMs;
  const currentMs = () => Math.max(0, Math.min(durationMs, Math.floor(state().time * 1000)));
  const stepTarget = (direction:-1 | 1) => adjacentFrame(currentMs(),durationMs,direction,visibleFrame());

  async function fetchFrame(positionMs:number, current:() => boolean, clipboard = false) {
    const next = ++revision;
    const reply = await requestOperation(props.request,"video-frame",
      clipboard ? {revision:next,positionMs,copyToClipboard:true} : {revision:next,positionMs},
      value => parseVideoFrame(value,next,positionMs,durationMs,clipboard), current);
    if (reply === "failed" || !current()) throw Error("Video frame unavailable");
    const info = await lstat(join(dirname(props.request),reply.asset));
    if (!info.isFile() || !info.size || info.size > 12 * 1024 * 1024 || !current()) throw Error("Invalid video frame");
    return reply;
  }

  async function paintPausedSeek() {
    if (busy() || !pendingSeekFrame) return;
    busy.set(true);
    const current = () => live && !failed();
    try {
      while (current() && pendingSeekFrame) {
        const {positionMs,intent} = pendingSeekFrame;
        pendingSeekFrame = undefined;
        try {
          // Let the current mailbox operation finish before submitting the
          // newest seek; discard its pixels if the transport has moved on.
          const reply = await fetchFrame(positionMs,current);
          if (current() && playIntent === intent && !state().playing) seekFrame.set(reply);
        } catch { /* The native seek still takes effect on resume. */ }
      }
    } finally { if (live) busy.set(false); }
  }

  async function videoFrame(direction:-1 | 0 | 1) {
    if (!canStep()) return;
    const copying = direction === 0, intent = playIntent;
    const liveRequest = () => live && !failed();
    const current = () => liveRequest() && playIntent === intent && !state().playing;
    const position = currentMs();
    busy.set(true);
    try {
      if (copying) {
        const reply = await fetchFrame(visibleFrame()?.positionMs ?? position, liveRequest, true);
        if (!current()) return;
        // Keep the raster mounted (and its lease fresh) even when only copying.
        if (frame()) frame.set(reply);
        else if (seekFrame()) seekFrame.set(reply);
        props.onFeedback(reply.clipboardStatus === "ok" ? (zh ? "已复制当前帧" : "Frame copied") :
          reply.clipboardStatus === "busy" ? (zh ? "剪贴板正忙，请重试。" : "Clipboard busy. Try again.") :
          (zh ? "无法复制当前帧" : "Couldn’t copy frame"));
      } else {
        const reference = visibleFrame() ?? await fetchFrame(position,liveRequest);
        if (!current()) return;
        const target = adjacentFrame(position,durationMs,direction,reference);
        if (target === null) {
          props.onFeedback(direction === -1 ? (zh ? "已是第一帧" : "First frame") : (zh ? "已是最后一帧" : "Last frame"));
          return;
        }
        const reply = await fetchFrame(target,liveRequest);
        if (current()) seek(reply.frameTime100ns / 10_000_000, reply);
      }
    } catch {
      if (current()) props.onFeedback(copying ? (zh ? "无法复制当前帧" : "Couldn’t copy frame") :
        (zh ? "无法显示相邻帧" : "Couldn’t display adjacent frame"));
    } finally {
      if (live) {
        busy.set(false);
        void paintPausedSeek();
      }
    }
  }

  effect(() => {
    if (!canStep() || !props.keyboard()) return;
    return keymap.bind({"mod+c":() => void videoFrame(0)},
      {when:"always",overFocused:true});
  });
  function skip(direction:-1 | 1) {
    if (!failed()) seek(videoSeekTarget(state().time,state().duration,direction));
  }
  effect(() => isVideo && props.keyboard() ? keymap.bind({left:() => skip(-1),right:() => skip(1)},
    {when:"notEditing",overFocused:true,repeat:true}) : undefined);
  function setLevel(event: TransportEvent) {
    if (!live || failed()) return;
    const next = dispatch(event);
    if (audio) audio.volume = next.muted ? 0 : next.volume;
  }

  effect(() => {
    props.onSpace(togglePlay);
    function openAudio(url:string) {
      try {
        audio = new AudioPlayer(url, {volume:initial.muted ? 0 : initial.volume});
        unsub = [audio.on("load", event => loaded(event.duration)),
          audio.on("progress", event => progress(event.currentTime, event.duration)),
          audio.on("end", ended), audio.on("error", fail)];
        audio.preload();
      } catch { fail(); }
    }
    if (pending) {
      const current = () => live && !failed();
      void requestPlaybackSource(props.request,props.media,props.size,current)
        .then(url => {
          if (!current()) return;
          source.set(url);
          if (isVideo) {
            ready.set(true);
            if (pendingSeek !== undefined) startVideo();
          }
          else { timer = setTimeout(fail,1800); openAudio(url); }
        }).catch(() => { if (current()) fail(); });
    } else if (!isVideo && props.src) openAudio(props.src);
    else if (isVideo && pendingSeek !== undefined) startVideo();
    return () => {
      live = false;
      if (pending) cancelSessionPart(props.request,"media-playback");
      clearTimeout(timer);
      disposeAudio();
      props.onSpace(undefined);
    };
  });

  const position = () => state().scrubbing ?? state().time;
  return <If when={!failed()} else={<PreviewStatus name={props.name} size={byteLabel(props.size)}
    reason={noticeReason({kind:"failed",code:"media-failed"},zh)}/> }>
    <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",paddingTop:isVideo ? 0 : props.headerInset ?? chrome.height,backgroundColor:palette.imageCanvas}}>
      <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",alignItems:"center",justifyContent:"center",overflow:"hidden"}}
        onLayout={({bounds}) => viewport.set(bounds.size)}>
        {isVideo && !nativeVideo() ? <Image src={pathToFileURL(join(dirname(props.request),"media-cover.jpg")).href}
          fadeDuration={0} onLoad={() => props.onCoverReady?.()} onError={() => source() ? startVideo() : fail()}
          style={{width:"100%",height:"100%",objectFit:"contain",scale:zoomedFit()}}/> :
          isVideo && source() ? <Video src={source()!} paused={!state().playing} controls={false} volume={state().volume} muted={state().muted}
          style={{width:"100%",height:"100%",objectFit:"contain",scale:zoomedFit()}} ref={value => { video = value; }}
          onLoad={event => {
            if (event.size && !validPixels(event.size.width,event.size.height,"video")) { fail(); return; }
            loaded(event.duration);
          }} onProgress={event => progress(event.currentTime,event.duration)}
          onEnd={ended} onError={fail}/> : <View style={{opacity:0.85}}><Icon name="audio" size={60 * props.scale}/></View>}
        <If when={visibleFrame()}>{sample => <Image src={pathToFileURL(join(dirname(props.request),sample().asset)).href}
          accessibilityLabel={zh ? "暂停的视频帧" : "Paused video frame"} fadeDuration={0}
          style={{position:"absolute",top:0,left:0,width:"100%",height:"100%",backgroundColor:palette.imageCanvas,
            objectFit:"contain",scale:zoomedFit(),pointerEvents:"none"}}/>}</If>
      </View>
      <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
        style={{width:"100%",flexDirection:"column",flexShrink:0,paddingHorizontal:space.md,paddingVertical:space.sm,
          backgroundColor:palette.canvas,borderTopWidth:1,borderColor:palette.line}}>
        <PlayerSlider label={zh ? "播放进度" : "Playback position"} value={position()} max={state().duration}
          step={0} disabled={!ready()} onChange={value => dispatch({type:"scrub",value})} onEnd={seek}/>
        <View style={{flexDirection:"row",alignItems:"center",gap:space.xs,flexWrap:"wrap"}}>
          <ChromeButton label={state().playing ? (zh ? "暂停" : "Pause") : (zh ? "播放" : "Play")}
            icon={state().playing ? "pause" : "play"} primary disabled={!ready()} onPress={togglePlay}/>
          <Text style={{flexGrow:1,fontSize:type.chrome * props.scale,numberOfLines:1,fontVariant:["tabular-nums"],color:palette.fg}}>
            {ready() ? `${mediaTime(position())}${frame() ? "." + String(Math.floor(frame()!.frameTime100ns / 10_000) % 1000).padStart(3,"0") : ""} / ${mediaTime(state().duration)}` : zh ? "正在加载…" : "Loading…"}
          </Text>
          {isVideo ? <>
            <ChromeTextButton label={zh ? "退 5 秒" : "−5 s"} disabled={!ready()} onPress={() => skip(-1)}/>
            <ChromeTextButton label={zh ? "进 5 秒" : "+5 s"} disabled={!ready()} onPress={() => skip(1)}/>
          </> : null}
          {frameEnabled ? <>
            <ChromeButton label={zh ? "上一帧" : "Previous frame"} icon="previous"
              disabled={!canStep() || stepTarget(-1) === null} onPress={() => void videoFrame(-1)}/>
            <ChromeButton label={zh ? "下一帧" : "Next frame"} icon="next"
              disabled={!canStep() || stepTarget(1) === null} onPress={() => void videoFrame(1)}/>
            <ChromeButton label={zh ? "复制当前帧" : "Copy frame"} shortcut="Ctrl+C" icon="copy"
              disabled={!canStep()} onPress={() => void videoFrame(0)}/>
          </> : null}
          <ChromeButton label={state().muted ? (zh ? "取消静音" : "Unmute") : (zh ? "静音" : "Mute")}
            icon={state().muted || state().volume === 0 ? "mute" : "volume"} disabled={!ready()}
            onPress={() => setLevel({type:"mute"})}/>
          <View style={{width:72}}>
            <PlayerSlider label={zh ? "音量" : "Volume"} value={state().muted ? 0 : state().volume} max={1} step={0.01}
              disabled={!ready()} onChange={value => setLevel({type:"volume",value})}/>
          </View>
        </View>
      </View>
    </View>
  </If>;
}
