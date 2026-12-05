import { AudioPlayer, Image, Text, Video, View, computed, effect, keymap, signal } from "nsh";
import type { VideoRef } from "nsh/types";
import { videoSeekTarget } from "../preview-interaction";
import { Slider } from "nsh/base";
import { adjacentFrame, byteLabel, control, mediaTime, transport, validPixels,
  type Playback, type TransportEvent, type VideoFrame } from "../preview-content";
import { dirname, join } from "path";
import { pathToFileURL } from "url";
import { cancelSessionPart, mediaPlaybackCurrent } from "../session-parts";
import { requestPlaybackSource } from "./media-playback-part";
import { pausedVideoFrames, videoFrameLane } from "./video-frame-preview";
import { videoHandoffProgressMs, videoPlaybackHandoff } from "./video-playback-handoff";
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
  request:string; frameEnabled?:true; scale:number; keyboard:() => boolean; onFeedback:(label:string) => void;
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
  const playbackCurrent = pending ? mediaPlaybackCurrent(props.request) : undefined;
  const ready = signal(initialCover && !pending), failed = signal(false), engineLoaded = signal(false);
  const cover = signal<"loading" | "shown" | "absent">(initialCover ? "loading" : "absent");
  const zh = props.zh, isVideo = props.media.kind === "video";
  const frameEnabled = isVideo && props.frameEnabled === true;
  const durationMs = props.media.durationMs;
  const frameLayers = signal<{shown?:VideoFrame; loading?:VideoFrame}>({});
  const layerList = () => [frameLayers().shown,frameLayers().loading].filter((f): f is VideoFrame => !!f);
  const exactAt = signal<{frame:VideoFrame; stepped:boolean} | undefined>(undefined), busy = signal(false);
  const handingOff = signal(false);
  const sliderFocused = signal(false);
  const videoSource = () => isVideo && cover() !== "loading" ? source() : undefined;
  let audio: AudioPlayer | undefined, video: VideoRef | undefined, live = true;
  let videoDuration: number | undefined;
  let unsub: (() => void)[] = [];
  let pendingSeek = initial.time || undefined;
  let coverPaintFrame: number | undefined;
  let audioTimer = isVideo || pending ? undefined : setTimeout(fail,1800);
  const handoff = videoPlaybackHandoff({now:() => performance.now(), after:setTimeout, clear:clearTimeout,
    paint:requestAnimationFrame, cancelPaint:cancelAnimationFrame}, result => {
    handingOff.set(false);
    if (!live || failed() || !state().playing || state().scrubbing !== null) return;
    if ("time" in result) {
      frameLayers.set({});
      dispatch({type:"progress",value:result.time});
    } else {
      // Do not reveal a stale/empty native texture or let the clock drift
      // behind the retained still. The next Play retries this position.
      pendingSeek = state().time;
      dispatch({type:"toggle"});
      props.onFeedback(zh ? "视频未能开始播放，请重试。" : "Video didn’t start. Try again.");
    }
  });
  const frameActions = frameEnabled ? pausedVideoFrames(durationMs,videoFrameLane(props.request,durationMs),{
    busy:busy.set,
    boundary:direction => props.onFeedback(direction === -1 ? (zh ? "已是第一帧" : "First frame") :
      (zh ? "已是最后一帧" : "Last frame")),
    error:kind => props.onFeedback(kind === "copy" ? (zh ? "无法复制当前帧" : "Couldn’t copy frame") :
      (zh ? "无法显示相邻帧" : "Couldn’t display adjacent frame")),
    show:showExactFrame,
  }) : undefined;
  effect(() => {
    if (!videoSource() || engineLoaded() || failed()) return;
    const timeout = setTimeout(fail,5000);
    return () => clearTimeout(timeout);
  });
  function afterCoverPaint(next: () => void) {
    if (coverPaintFrame !== undefined) cancelAnimationFrame(coverPaintFrame);
    coverPaintFrame = requestAnimationFrame(() => {
      coverPaintFrame = requestAnimationFrame(() => {
        coverPaintFrame = undefined;
        if (live && !failed()) next();
      });
    });
  }
  function coverLoaded() {
    if (!live || failed() || cover() !== "loading" || coverPaintFrame !== undefined) return;
    props.onCoverReady?.();
    // Give the cover a paint before initializing Media Foundation, even when
    // the source was already staged by the time the image loaded.
    afterCoverPaint(() => { if (cover() === "loading") cover.set("shown"); });
  }
  function coverError() {
    if (!live || failed() || cover() !== "loading") return;
    if (!source() && !pending) { fail(); return; }
    cover.set("absent");
    // The broker can wait for the ready marker before making the stream
    // available. Present the fallback without waiting for player metadata.
    afterCoverPaint(() => props.onCoverReady?.());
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
  function releasePlayback() {
    if (playbackCurrent?.()) cancelSessionPart(props.request,"media-playback");
  }
  function fail() {
    if (!live || failed()) return;
    releasePlayback();
    stopHandoff();
    frameActions?.reset();
    clearTimeout(audioTimer);
    disposeAudio();
    failed.set(true); // Unmounts the native video view and shuts its engine down.
    if (initialCover) requestAnimationFrame(() => { if (live) props.onCoverReady?.(); });
    props.onActionFocus(false);
  }
  function loaded(duration: number) {
    if (!live || failed() || engineLoaded()) return;
    clearTimeout(audioTimer);
    dispatch({type:"duration",value:duration});
    ready.set(true);
    const target = pendingSeek;
    if (target !== undefined) {
      pendingSeek = undefined;
      try {
        const time = Math.min(state().duration,target);
        if (isVideo) {
          if (state().playing && state().scrubbing === null) startHandoff(time);
          video?.seek(time);
        } else audio?.seek(time);
      } catch { fail(); return; }
    }
    engineLoaded.set(true);
  }
  function videoRef(value: VideoRef | undefined) {
    // Do not consume the queued seek until both metadata and the ref exist.
    video = value;
    if (video && videoDuration !== undefined) loaded(videoDuration);
  }
  function progress(currentTime: number, duration: number) {
    if (!live || failed() || !engineLoaded() || !state().playing) return;
    if (isVideo) {
      if (state().scrubbing !== null) return;
      if (handingOff()) { handoff.progress(currentTime); return; }
      if (currentTime < state().time) return;
    }
    if (state().duration !== duration) dispatch({type:"duration",value:duration});
    dispatch({type:"progress",value:currentTime});
  }
  function ended() {
    if (!live || failed() || !engineLoaded()) return;
    if (isVideo && (!state().playing || !handoff.acceptsEnd(state().duration))) return;
    stopHandoff();
    dispatch({type:"ended"});
  }
  function startHandoff(target:number) { handoff.start(target); handingOff.set(true); }
  function stopHandoff() { handoff.cancel(); handingOff.set(false); }
  function discardUnshownFrame() {
    const {shown,loading} = frameLayers();
    if (loading) frameLayers.set({shown});
    exactAt.set(undefined);
  }
  function scrub(seconds:number) {
    if (!live || failed() || !ready() || !Number.isFinite(seconds)) return;
    if (isVideo && state().scrubbing === null) {
      stopHandoff();
      discardUnshownFrame();
      frameActions?.reset(true);
    }
    dispatch({type:"scrub",value:seconds});
  }
  function seek(seconds:number) {
    if (!live || failed() || !ready() || !Number.isFinite(seconds)) return;
    if (isVideo) {
      stopHandoff();
      discardUnshownFrame();
    }
    const next = dispatch({type:"seek",value:seconds});
    try {
      if (!isVideo) { audio?.seek(next.time); return; }
      if (frameActions && !next.playing) {
        // Don't issue a native seek per paused frame. The overlay is the
        // preview; resume seeks once, to the latest committed position.
        pendingSeek = next.time;
        frameActions.seek(currentMs());
        return;
      }
      if (!engineLoaded()) { pendingSeek = next.time; return; }
      pendingSeek = undefined;
      if (next.playing) startHandoff(next.time);
      video?.seek(next.time);
    } catch { fail(); }
  }
  function togglePlay() {
    if (!live || !ready() || failed()) return;
    try {
      const previous = state();
      if (!isVideo) {
        if (previous.ended) seek(0);
        if (dispatch({type:"toggle"}).playing) void audio?.play().catch(() => { if (live && state().playing) fail(); });
        else audio?.pause();
        return;
      }
      if (previous.playing) {
        if (handingOff()) pendingSeek = previous.time;
        stopHandoff();
      } else {
        frameActions?.reset(true);
        discardUnshownFrame();
        const target = previous.scrubbing ?? (previous.ended ? 0 : undefined);
        if (target !== undefined) pendingSeek = dispatch({type:"seek",value:target}).time;
        if (engineLoaded() && (pendingSeek !== undefined || frameLayers().shown)) {
          startHandoff(state().time);
          if (pendingSeek !== undefined) video?.seek(pendingSeek);
          pendingSeek = undefined;
        }
      }
      dispatch({type:"toggle"});
    } catch { fail(); }
  }

  const canStep = computed(() => frameEnabled && ready() && !failed() && !state().playing && state().scrubbing === null);
  const canCopy = () => canStep() && !busy();
  const currentMs = () => Math.max(0, Math.min(durationMs, Math.floor(state().time * 1000)));
  const stepTarget = (direction:-1 | 1) => adjacentFrame(currentMs(),durationMs,direction,exactAt()?.frame);
  const stepFraction = () => {
    const exact = exactAt();
    return exact?.stepped ? "." + String(Math.floor(exact.frame.frameTime100ns / 10_000) % 1000).padStart(3,"0") : "";
  };
  function stepFrame(direction:-1 | 1) { if (canStep()) frameActions?.step(currentMs(),direction); }
  function copyFrame() { if (canCopy()) frameActions?.copy(currentMs()); }

  function showExactFrame(reply:VideoFrame, kind:"seek" | "step" | "copy") {
    if (!live || !canStep()) return;
    if (kind === "copy") {
      props.onFeedback(reply.clipboardStatus === "ok" ? (zh ? "已复制当前帧" : "Frame copied") :
        reply.clipboardStatus === "busy" ? (zh ? "剪贴板正忙，请重试。" : "Clipboard busy. Try again.") :
        (zh ? "无法复制当前帧" : "Couldn’t copy frame"));
      if (exactAt()?.frame.frameTime100ns !== reply.frameTime100ns) return;
    } else {
      exactAt.set({frame:reply,stepped:kind === "step"});
      if (kind === "step") pendingSeek = dispatch({type:"seek",value:reply.frameTime100ns / 10_000_000}).time;
    }
    // Windows clears an Image's bitmap on a src change. Load at most one
    // replacement underneath the visible still, then swap without a gap.
    frameLayers.set({shown:frameLayers().shown,loading:reply});
  }
  function imageLoaded(sample:VideoFrame) {
    if (live && frameLayers().loading === sample) frameLayers.set({shown:sample});
  }
  function imageFailed(sample:VideoFrame) {
    if (live && frameLayers().loading === sample) frameLayers.set({shown:frameLayers().shown});
  }

  effect(() => {
    if (!canCopy() || !props.keyboard()) return;
    return keymap.bind({"mod+c":copyFrame},{when:"notEditing",overFocused:true});
  });
  effect(() => canStep() && props.keyboard() ? keymap.bind({",":() => stepFrame(-1),".":() => stepFrame(1)},
    {when:"notEditing",repeat:true}) : undefined);
  effect(() => {
    if (!isVideo || !ready() || failed() || !props.keyboard()) return;
    // NSH's slider thumb has a no-op onPress to take focus. Only override
    // Space on the sliders; focused buttons still get their own press.
    return keymap.bind("space",togglePlay,{when:"notEditing",forFocus:sliderFocused()});
  });
  const sliderFocusIn = () => sliderFocused.set(true), sliderFocusOut = () => sliderFocused.set(false);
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
    if (playbackCurrent?.()) {
      const current = () => live && !failed() && playbackCurrent();
      void requestPlaybackSource(props.request,props.media,props.size,current)
        .then(url => {
          if (!current()) return;
          source.set(url);
          if (isVideo) ready.set(true);
          else { audioTimer = setTimeout(fail,1800); openAudio(url); }
        }).catch(() => { if (current()) fail(); });
    } else if (!isVideo && props.src) openAudio(props.src);
    return () => {
      live = false;
      releasePlayback();
      handoff.cancel();
      frameActions?.reset();
      if (coverPaintFrame !== undefined) cancelAnimationFrame(coverPaintFrame);
      clearTimeout(audioTimer);
      disposeAudio();
      props.onSpace(undefined);
    };
  });

  const position = () => state().scrubbing ?? state().time;
  return <If when={!failed()} else={<PreviewStatus name={props.name} size={byteLabel(props.size)}
    reason={noticeReason({kind:"failed",code:"media-failed"},zh)}/> }>
    <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",paddingTop:isVideo ? 0 : props.headerInset ?? chrome.height,backgroundColor:palette.imageCanvas}}>
      <View style={{flex:1,minHeight:0,width:"100%",flexDirection:"column",alignItems:"center",justifyContent:"center",overflow:"hidden"}}>
        {/* Windows onLoad reports metadata. Keep the cover behind the transparent
            video surface until the renderer actually has a decoded frame to draw. */}
        <If when={cover() !== "absent"}><Image src={pathToFileURL(join(dirname(props.request),"media-cover.jpg")).href}
          fadeDuration={0} onLoad={coverLoaded} onError={coverError}
          style={{width:"100%",height:"100%",objectFit:"contain",scale:props.scale}}/></If>
        <If when={videoSource()}>{url => <Video src={url()} paused={!engineLoaded() || !state().playing}
          controls={false} volume={state().volume} muted={state().muted}
          progressUpdateInterval={handingOff() ? videoHandoffProgressMs : 250}
          style={{position:"absolute",top:0,left:0,width:"100%",height:"100%",objectFit:"contain",scale:props.scale,zIndex:1,
            opacity:engineLoaded() ? 1 : 0}} ref={videoRef}
          onLoad={event => {
            if (!live || failed()) return;
            if (event.size && !validPixels(event.size.width,event.size.height,"video")) { fail(); return; }
            videoDuration = event.duration;
            if (video) loaded(videoDuration);
          }} onProgress={event => progress(event.currentTime,event.duration)} onBuffer={event => handoff.buffering(event.isBuffering)}
          onEnd={ended} onError={fail}/>}</If>
        {!isVideo ? <View style={{opacity:0.85}}><Icon name="audio" size={60 * props.scale}/></View> : null}
        <Each of={layerList()} key={sample => sample.asset}>{sample => <Image src={pathToFileURL(join(dirname(props.request),sample().asset)).href}
          accessibilityLabel={zh ? "暂停的视频帧" : "Paused video frame"} accessibilityElementsHidden={frameLayers().shown !== sample()}
          fadeDuration={0} onLoad={() => imageLoaded(sample())} onError={() => imageFailed(sample())}
          style={{position:"absolute",top:0,left:0,width:"100%",height:"100%",backgroundColor:palette.imageCanvas,zIndex:2,
            opacity:frameLayers().shown === sample() ? 1 : 0,objectFit:"contain",scale:props.scale,pointerEvents:"none"}}/>}</Each>
      </View>
      <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
        style={{width:"100%",flexDirection:"column",flexShrink:0,paddingHorizontal:space.md,paddingVertical:space.sm,
          backgroundColor:palette.canvas,borderTopWidth:1,borderColor:palette.line}}>
        <View onFocusIn={sliderFocusIn} onFocusOut={sliderFocusOut}>
          <PlayerSlider label={zh ? "播放进度" : "Playback position"} value={position()} max={state().duration}
            step={0} disabled={!ready()} onChange={scrub} onEnd={seek}/>
        </View>
        <View style={{flexDirection:"row",alignItems:"center",gap:space.xs,flexWrap:"wrap"}}>
          <ChromeButton label={state().playing ? (zh ? "暂停" : "Pause") : (zh ? "播放" : "Play")}
            icon={state().playing ? "pause" : "play"} primary disabled={!ready()} onPress={togglePlay}/>
          <Text style={{flexGrow:1,fontSize:type.chrome * props.scale,numberOfLines:1,fontVariant:["tabular-nums"],color:palette.fg}}>
            {ready() ? `${mediaTime(position())}${stepFraction()} / ${mediaTime(state().duration)}` : zh ? "正在加载…" : "Loading…"}
          </Text>
          {isVideo ? <>
            <ChromeTextButton label={zh ? "退 5 秒" : "−5 s"} disabled={!ready()} onPress={() => skip(-1)}/>
            <ChromeTextButton label={zh ? "进 5 秒" : "+5 s"} disabled={!ready()} onPress={() => skip(1)}/>
          </> : null}
          {frameEnabled ? <>
            <ChromeButton label={zh ? "上一帧" : "Previous frame"} shortcut="," icon="previous"
              disabled={!canStep() || stepTarget(-1) === null} onPress={() => stepFrame(-1)}/>
            <ChromeButton label={zh ? "下一帧" : "Next frame"} shortcut="." icon="next"
              disabled={!canStep() || stepTarget(1) === null} onPress={() => stepFrame(1)}/>
            <ChromeButton label={zh ? "复制当前帧" : "Copy frame"} shortcut="Ctrl+C" icon="copy"
              disabled={!canCopy()} onPress={copyFrame}/>
          </> : null}
          <ChromeButton label={state().muted ? (zh ? "取消静音" : "Unmute") : (zh ? "静音" : "Mute")}
            icon={state().muted || state().volume === 0 ? "mute" : "volume"} disabled={!ready()}
            onPress={() => setLevel({type:"mute"})}/>
          <View style={{width:72}} onFocusIn={sliderFocusIn} onFocusOut={sliderFocusOut}>
            <PlayerSlider label={zh ? "音量" : "Volume"} value={state().muted ? 0 : state().volume} max={1} step={0.01}
              disabled={!ready()} onChange={value => setLevel({type:"volume",value})}/>
          </View>
        </View>
      </View>
    </View>
  </If>;
}
