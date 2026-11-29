import { AudioPlayer, Text, Video, View, effect, signal } from "nsh";
import type { VideoRef } from "nsh/types";
import { Slider } from "nsh/base";
import { control, mediaTime, transport, validPixels, type Playback, type TransportEvent } from "../preview-content";
import { noticeReason } from "../preview-notice";
import { byteLabel } from "./OverviewPreview";
import { ChromeButton, Icon, PreviewStatus } from "./PreviewChrome";
import { chrome, palette, radius, space, type } from "./preview-theme";

function PlayerSlider(props: {label: string; value: number; max: number; step: number; disabled: boolean;
  onChange: (value: number) => void; onEnd?: (value: number) => void}) {
  return <Slider accessibilityLabel={props.label} value={props.value} min={0} max={props.max} step={props.step}
    disabled={props.disabled} class="justify-center px-1.5" style={{height:26}} disabledStyle={{opacity:0.45}}
    trackStyle={{height:24,justifyContent:"center"}} indicatorStyle={{height:4,backgroundColor:palette.line,borderRadius:radius.control}}
    rangeStyle={{backgroundColor:palette.link,borderRadius:radius.control}}
    thumbClass="focus-visible:ring-2" thumbStyle={{width:12,height:12,borderRadius:radius.control,backgroundColor:palette.fg}}
    onChange={({value}) => { if (typeof value === "number") props.onChange(value); }}
    onChangeEnd={({value}) => { if (typeof value === "number") props.onEnd?.(value); }}/>;
}

export function MediaPreview(props: {media: Playback; src: string; name: string; size: number; zh: boolean;
  onActionFocus: (focused: boolean) => void; onSpace: (toggle: (() => void) | undefined) => void}) {
  const initial = transport(props.media.durationMs / 1000), state = signal(initial);
  const ready = signal(false), failed = signal(false);
  const zh = props.zh, isVideo = props.media.kind === "video";
  let audio: AudioPlayer | undefined, video: VideoRef | undefined, live = true;
  let unsub: (() => void)[] = [];
  const timer = setTimeout(fail, 4500);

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
    clearTimeout(timer);
    disposeAudio();
    failed.set(true); // Unmounts the native video view and shuts its engine down.
    props.onActionFocus(false);
  }
  function loaded(duration: number) {
    if (!live || failed()) return;
    clearTimeout(timer);
    dispatch({type:"duration",value:duration});
    ready.set(true);
  }
  function progress(currentTime: number, duration: number) {
    if (!live || failed() || !state().playing) return;
    if (state().duration !== duration) dispatch({type:"duration",value:duration});
    dispatch({type:"progress",value:currentTime});
  }
  function ended() { if (live && !failed()) dispatch({type:"ended"}); }
  function seek(seconds: number) {
    if (!live || !ready() || !Number.isFinite(seconds)) return;
    const next = dispatch({type:"seek",value:seconds});
    try { isVideo ? video?.seek(next.time) : audio?.seek(next.time); }
    catch { fail(); }
  }
  function togglePlay() {
    if (!live || !ready() || failed()) return;
    const replay = state().ended;
    if (replay) seek(0);
    const next = dispatch({type:"toggle"});
    try {
      if (next.playing) void audio?.play().catch(() => { if (live && state().playing) fail(); });
      else audio?.pause();
    } catch { fail(); }
  }
  function setLevel(event: TransportEvent) {
    if (!live || failed()) return;
    const next = dispatch(event);
    if (audio) audio.volume = next.muted ? 0 : next.volume;
  }

  effect(() => {
    props.onSpace(togglePlay);
    if (!isVideo) {
      try {
        audio = new AudioPlayer(props.src, {volume:initial.volume});
        unsub = [audio.on("load", event => loaded(event.duration)),
          audio.on("progress", event => progress(event.currentTime, event.duration)),
          audio.on("end", ended), audio.on("error", fail)];
        audio.preload();
      } catch { fail(); }
    }
    return () => {
      live = false;
      clearTimeout(timer);
      disposeAudio();
      props.onSpace(undefined);
    };
  });

  const position = () => state().scrubbing ?? state().time;
  return <If when={!failed()} else={<PreviewStatus name={props.name} size={byteLabel(props.size)}
    reason={noticeReason({kind:"failed",code:"media-failed"},zh)}/> }>
    <View style={{flex:1,minHeight:0,paddingTop:isVideo ? 0 : chrome.height,backgroundColor:palette.imageCanvas}}>
      <View style={{flex:1,minHeight:0,alignItems:"center",justifyContent:"center"}}>
        {isVideo ? <Video src={props.src} paused={!state().playing} controls={false} volume={state().volume} muted={state().muted}
          style={{width:"100%",height:"100%",objectFit:"contain"}} ref={value => { video = value; }}
          onLoad={event => {
            if (event.size && !validPixels(event.size.width,event.size.height,true)) { fail(); return; }
            loaded(event.duration);
          }} onProgress={event => progress(event.currentTime,event.duration)}
          onEnd={ended} onError={fail}/> : <View style={{opacity:0.85}}><Icon name="audio" size={60}/></View>}
      </View>
      <View onFocusIn={() => props.onActionFocus(true)} onFocusOut={() => props.onActionFocus(false)}
        style={{paddingHorizontal:space.md,paddingBottom:space.sm,paddingTop:space.xs,
          backgroundColor:palette.canvas,borderTopWidth:1,borderColor:palette.line}}>
        <PlayerSlider label={zh ? "播放进度" : "Playback position"} value={position()} max={state().duration}
          step={0} disabled={!ready()} onChange={value => dispatch({type:"scrub",value})} onEnd={seek}/>
        <View style={{flexDirection:"row",alignItems:"center",gap:space.sm}}>
          <ChromeButton label={state().playing ? (zh ? "暂停" : "Pause") : (zh ? "播放" : "Play")}
            icon={state().playing ? "pause" : "play"} primary disabled={!ready()} onPress={togglePlay}/>
          <Text style={{flex:1,minWidth:0,fontSize:type.chrome,numberOfLines:1,fontVariant:["tabular-nums"],color:palette.fg}}>
            {ready() ? `${mediaTime(position())} / ${mediaTime(state().duration)}` : zh ? "正在加载…" : "Loading…"}
          </Text>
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
