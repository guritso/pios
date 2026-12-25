/* A single peer, native Bluetooth Classic A2DP Source (SBC).
 * The scheduler owns BTstack; app syscalls only enqueue PCM and control
 * requests. Never touch the VBC, ADI codec or speaker amplifier here.
 */
#include "a2dp_audio.h"
#include "classic/a2dp_source.h"
#include "classic/btstack_sbc.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"
#include "btstack_event.h"
#include "pios.h"
#include "pios/proc.h"
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include <stdio.h>
#include <string.h>

#define Q_FRAMES 2048u
#define MEDIA_MAX 220u
/* Keep a short real-time tail so the sink's DAC can play already buffered
 * audio before SUSPEND. Its optional AVDTP delay report may extend this. */
#define DEFAULT_DRAIN_MS 250u
#define DELAY_MARGIN_MS 50u
#define SBC_PACKET_FRAMES 2u
#define SBC_FRAME_MAX 77u
static int16_t queue[Q_FRAMES][2];
static unsigned head, count, in_rate, in_channels, phase;
static int owner, ready, wanted, configured, opened, streaming, pending, muted;
static int start_pending, pause_pending;
static int disconnecting;
static uint16_t cid;
static uint8_t seid, error;
static unsigned rate, block_frames, frame_bytes, bitpool, credit, fraction_scale;
static unsigned drain_ms=DEFAULT_DRAIN_MS, gap_frames, drain_frames, packet_frames;
static unsigned tx_frames, silence_run;
static uint32_t retry_at;
static uint8_t silence_frame[SBC_FRAME_MAX];
static uint32_t last_ms, timestamp, deadline;
static unsigned packets, bytes_sent, frames_in, underruns, stalls;
static unsigned encoded_frames, reused_frames, suspends;
static uint8_t service[192], configuration[4], media[MEDIA_MAX];
static int16_t pcm[128*2];
static btstack_sbc_encoder_state_t encoder;
static const uint8_t capabilities[] = {
    (AVDTP_SBC_44100 << 4) | (AVDTP_SBC_48000 << 4) |
    AVDTP_SBC_STEREO | AVDTP_SBC_JOINT_STEREO,
    (AVDTP_SBC_BLOCK_LENGTH_16 << 4) | (AVDTP_SBC_SUBBANDS_8 << 2) |
    AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS,
    2, 32
};

static void clear_pcm(void)
{
    head=count=phase=credit=0;
    tx_frames=gap_frames=0;
    retry_at=0;
}
static void clear_link(void)
{
    cid=0;
    configured=opened=streaming=pending=disconnecting=start_pending=pause_pending=0;
    packet_frames=silence_run=0;
    drain_ms=DEFAULT_DRAIN_MS;
    clear_pcm();
}

int bt_pcm_open(int pid)
{
    if (pid<=0) return -EINVAL_;
    if (owner || count || tx_frames) return -EBUSY_;
    if (!wanted || !opened) return -ENODEV_;
    owner=pid;
    in_rate=AUDIO_RATE;
    in_channels=1;
    head=count=phase=0;
    return 0;
}
void bt_pcm_close(void)
{
    owner=0;
    if(!wanted || !opened)clear_pcm();
}
int bt_pcm_set_rate(int pid, unsigned n)
{
    if (owner!=pid) return -EBADF_;
    if (count || tx_frames) return -EBUSY_;
    if (n!=8000 && n!=16000 && n!=22050 && n!=32000 && n!=44100 && n!=48000)
        return -EINVAL_;
    in_rate=n;
    phase=0;
    return 0;
}
int bt_pcm_set_channels(int pid, unsigned n)
{
    if (owner!=pid) return -EBADF_;
    if (count || tx_frames) return -EBUSY_;
    if (n!=1 && n!=2) return -EINVAL_;
    in_channels=n;
    return 0;
}
long bt_pcm_write(const void *input, unsigned size)
{
    if (!owner) return -EBADF_;
    if (!wanted || !opened) return -ENETDOWN_;
    unsigned stride=in_channels*2;
    if (size%stride) return -EINVAL_;
    if (!size) return 0;
    if (!input) return -EFAULT_;
    if (muted) return size;
    unsigned n=size/stride;
    if (n>Q_FRAMES-count) n=Q_FRAMES-count;
    if (!n) return -EAGAIN_;
    const uint8_t *p=input;
    for(unsigned i=0;i<n;i++,p+=stride){
        unsigned t=(head+count+i)&(Q_FRAMES-1);
        queue[t][0]=(int16_t)((unsigned)p[0]|((unsigned)p[1]<<8));
        queue[t][1]=in_channels==2?(int16_t)((unsigned)p[2]|((unsigned)p[3]<<8)):queue[t][0];
    }
    count+=n;
    frames_in+=n;
    return (long)(n*stride);
}

int bt_pcm_busy(void) { return owner || count || tx_frames; }
void bt_pcm_mute(int on)
{
    muted=!!on;
    if (muted) {
        /* Drop only unsent PCM/packets, preserve AVDTP and its clock.
           Already-sent samples cannot be withdrawn from the remote sink. */
        head=count=phase=credit=tx_frames=0;
        retry_at=0;
    }
}
/* Integer first-order interpolation. Rates refer to samples per channel.
 * On underrun the timeline advances with silence instead of repeating data. */
static int render(unsigned n)
{
    unsigned nonzero=0,gain=audio_pcm_gain;
    if(in_rate==rate && !phase){
        /* Queue already stores native-rate interleaved stereo (including
         * duplicated mono). Copy contiguous ring spans without resampling. */
        unsigned copied=count<n?count:n, first=Q_FRAMES-head;
        if(first>copied)first=copied;
        memcpy(pcm,queue+head,first*sizeof queue[0]);
        if(copied>first)memcpy(pcm+2*first,queue,(copied-first)*sizeof queue[0]);
        for(unsigned i=0;i<2*copied;i++){
            pcm[i]=audio_scale_pcm(pcm[i],gain);
            nonzero|=(uint16_t)pcm[i];
        }
        head=(head+copied)&(Q_FRAMES-1);count-=copied;
        if(copied)gap_frames=0;
        if(copied<n){
            memset(pcm+2*copied,0,(n-copied)*sizeof queue[0]);
            underruns+=n-copied;
            if(gap_frames<drain_frames)gap_frames+=n-copied;
        }
        return nonzero!=0;
    }
    for(unsigned i=0;i<n;i++){
        if(!count){
            /* The remainder cannot contain app samples. */
            memset(pcm+2*i,0,(n-i)*2*sizeof pcm[0]);
            underruns+=n-i;
            if(gap_frames<drain_frames)gap_frames+=n-i;
            phase=0;
            break;
        }
        gap_frames=0;
        unsigned next=(head+1)&(Q_FRAMES-1);
        int32_t f=(int32_t)((phase*fraction_scale)>>16);
        for(unsigned c=0;c<in_channels;c++){
            int32_t a=queue[head][c], b=count>1?queue[next][c]:a;
            pcm[2*i+c]=audio_scale_pcm((int16_t)(a+((b-a)*f >> 15)),gain);
            nonzero|=(uint16_t)pcm[2*i+c];
        }
        if(in_channels==1)pcm[2*i+1]=pcm[2*i];
        phase+=in_rate;
        while(phase>=rate){
            phase-=rate;
            if(count){head=(head+1)&(Q_FRAMES-1);count--;}
        }
    }
    return nonzero!=0;
}

/* The pinned Bluedroid SBC analysis filter has 10 * 8 samples of active
 * history per channel. One complete 128-sample zero block flushes it.
 * Encode a second zero block normally, then reuse those exact bytes while
 * the filter remains entirely zero. The encoder state is equivalent to
 * advancing another zero block; no skipped nonzero or partial-tail PCM.
 * Invalidate on every codec configuration and every nonzero PCM block. */
static int encode_frame(uint8_t *dst)
{
    int nonzero=render(block_frames);
    if(nonzero)silence_run=0;
    if(!nonzero && silence_run==2){
        memcpy(dst,silence_frame,frame_bytes);
        reused_frames++;
        return 1;
    }
    btstack_sbc_encoder_process_data(pcm);
    if(btstack_sbc_encoder_sbc_buffer_length()!=frame_bytes)return 0;
    memcpy(dst,btstack_sbc_encoder_sbc_buffer(),frame_bytes);
    encoded_frames++;
    if(!nonzero && ++silence_run==2)memcpy(silence_frame,dst,frame_bytes);
    return 1;
}

static int drain_needed(void)
{
    return owner || count || gap_frames<drain_frames;
}

static void send_media(void)
{
    pending=0;
    if(!wanted || !streaming || !configured || pause_pending)return;
    /* Reuse an encoded but unaccepted packet on a transient send failure:
     * PCM lives in the packet after it has left the queue. */
    if(!tx_frames){
        while(tx_frames<packet_frames && credit>=block_frames*1000u && drain_needed()){
            if(!encode_frame(media+1+tx_frames*frame_bytes)){error=0xff;wanted=0;return;}
            credit-=block_frames*1000u;
            tx_frames++;
        }
    }
    if(!tx_frames)return;
    media[0]=(uint8_t)tx_frames;
    unsigned n=1+tx_frames*frame_bytes;
    uint8_t status=a2dp_source_stream_send_media_payload_rtp(cid,seid,0,timestamp,media,n);
    if(!status){
        timestamp+=tx_frames*block_frames;
        tx_frames=0;retry_at=0;
        packets++;bytes_sent+=n;
    }else{
        error=status;stalls++;
        retry_at=last_ms+10;
    }
}
static void event(uint8_t type,uint16_t channel,uint8_t *p,uint16_t size)
{
    (void)channel;
    if(type!=HCI_EVENT_PACKET || size<3 || p[0]!=HCI_EVENT_A2DP_META ||
       size<2u+p[1])return;
    switch(p[2]){
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:{
        if(size<14)break;
        uint16_t c=a2dp_subevent_signaling_connection_established_get_a2dp_cid(p);
        uint8_t e=a2dp_subevent_signaling_connection_established_get_status(p);
        if(e){error=e;wanted=0;clear_link();}
        else if(!wanted || (cid && cid!=c))a2dp_source_disconnect(c);
        else cid=c;
        break;
    }
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:{
        if(size<18)break;
        if(a2dp_subevent_signaling_media_codec_sbc_configuration_get_a2dp_cid(p)!=cid || !wanted)break;
        unsigned ch=a2dp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(p);
        unsigned blocks=a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(p);
        unsigned bands=a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(p);
        unsigned mode=a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(p);
        unsigned alloc=a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(p);
        if(tx_frames){error=0xff;wanted=0;break;}
        rate=a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(p);
        bitpool=a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(p);
        unsigned min=a2dp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(p);
        if(ch!=2 || blocks!=16 || bands!=8 || (rate!=44100 && rate!=48000) ||
           (mode!=AVDTP_CHANNEL_MODE_JOINT_STEREO && mode!=AVDTP_CHANNEL_MODE_STEREO) ||
           alloc!=1 || min>bitpool || bitpool>32 || bitpool<2){
            wanted=0;error=0xff;break;
        }
        btstack_sbc_encoder_init(&encoder,SBC_MODE_STANDARD,blocks,bands,
            SBC_ALLOCATION_METHOD_LOUDNESS,rate,bitpool,
            mode==AVDTP_CHANNEL_MODE_JOINT_STEREO?SBC_CHANNEL_MODE_JOINT_STEREO:SBC_CHANNEL_MODE_STEREO);
        block_frames=btstack_sbc_encoder_num_audio_frames();
        fraction_scale=(1u<<31)/rate;
        /* SBC frame length: header + stereo scales + block bitpool
         * and, for joint stereo, the eight join flags. */
        frame_bytes=12+2*bitpool+(mode==AVDTP_CHANNEL_MODE_JOINT_STEREO);
        configured=block_frames==128 && frame_bytes && frame_bytes<=sizeof silence_frame;
        silence_run=phase=0;
        drain_frames=(rate*drain_ms+999u)/1000u;
        if(!configured){wanted=0;error=0xff;}
        break;
    }
    case A2DP_SUBEVENT_SIGNALING_DELAY_REPORT:{
        if(size<8 || a2dp_subevent_signaling_delay_report_get_a2dp_cid(p)!=cid ||
           a2dp_subevent_signaling_delay_report_get_local_seid(p)!=seid)break;
        unsigned delay=(a2dp_subevent_signaling_delay_report_get_delay_100us(p)+9u)/10u+DELAY_MARGIN_MS;
        drain_ms=delay>DEFAULT_DRAIN_MS?delay:DEFAULT_DRAIN_MS;
        if(rate)drain_frames=(rate*drain_ms+999u)/1000u;
        break;
    }
    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        if(size<14)break;
        if(a2dp_subevent_stream_established_get_a2dp_cid(p)!=cid)break;
        error=a2dp_subevent_stream_established_get_status(p);
        if(!error && wanted && configured){opened=1;timestamp=0;}
        else if(!error)error=0xff;
        if(error)wanted=0;
        break;
    case A2DP_SUBEVENT_STREAM_STARTED:
        if(size<6)break;
        if(a2dp_subevent_stream_started_get_a2dp_cid(p)!=cid || !wanted || !configured)break;
        {
            int limit=a2dp_max_media_payload_size(cid,seid);
            if(limit<(int)(frame_bytes+1)){error=0xff;wanted=0;break;}
            packet_frames=(unsigned)limit>=1+2*frame_bytes?SBC_PACKET_FRAMES:1;
            if(tx_frames>packet_frames){error=0xff;wanted=0;break;}
        }
        streaming=1;start_pending=0;credit=last_ms=0;error=0;
        break;
    case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
        if(size<6)break;
        if(a2dp_subevent_streaming_can_send_media_packet_now_get_a2dp_cid(p)==cid)
            send_media();
        break;
    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        if(size<6)break;
        if(a2dp_subevent_stream_suspended_get_a2dp_cid(p)==cid){
            streaming=pending=pause_pending=start_pending=0;credit=0;
            suspends++;
        }
        break;
    case A2DP_SUBEVENT_STREAM_RELEASED:
        if(size<6)break;
        if(a2dp_subevent_stream_released_get_a2dp_cid(p)==cid){wanted=0;opened=streaming=pending=0;clear_pcm();}
        break;
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        if(size<5)break;
        if(a2dp_subevent_signaling_connection_released_get_a2dp_cid(p)==cid){wanted=0;clear_link();}
        break;
    default:break;
    }
}

int bt_audio_init(void)
{
    a2dp_source_init();
    a2dp_source_register_packet_handler(event);
    avdtp_stream_endpoint_t *sep=a2dp_source_create_stream_endpoint(
        AVDTP_AUDIO,AVDTP_CODEC_SBC,capabilities,sizeof capabilities,
        configuration,sizeof configuration);
    if(!sep)return 0;
    seid=avdtp_stream_endpoint_seid(sep);
    sdp_init();
    a2dp_source_create_sdp_record(service,sdp_create_service_record_handle(),
        AVDTP_SOURCE_FEATURE_MASK_PLAYER,"PiOS Audio","PiOS");
    if(de_get_len(service)>sizeof service)return 0;
    ready=sdp_register_service(service)==ERROR_CODE_SUCCESS;
    return ready;
}
int bt_audio_control(unsigned op,int available,char *out)
{
    if(op==BT_OP_AUDIO_STATUS){
        /* enc = actual/cached SBC frames; p = completed suspends. */
        snprintf(out,MSG,"A2DP %s err=%02x\nrate=%u SBC=%u frame=%u\nowner=%d queued=%u in=%u\npackets=%u bytes=%u\nunderrun=%u stalls=%u\nenc=%u/%u p=%u",
            streaming?"streaming":opened?"ready":cid?"connecting":wanted?"requested":"off",
            error,rate,bitpool,frame_bytes,owner,count,frames_in,packets,bytes_sent,underruns,stalls,
            encoded_frames,reused_frames,suspends);
        return 0;
    }
    if(op==BT_OP_AUDIO_OFF){wanted=0;strcpy(out,"Audio disconnect requested");return 0;}
    if(op!=BT_OP_AUDIO_ON)return -EINVAL_;
    if(!ready || !available)return -ENETDOWN_;
    if(cid || wanted || owner)return -EBUSY_;
    error=0;
    packets=bytes_sent=frames_in=underruns=stalls=0;
    encoded_frames=reused_frames=suspends=0;
    wanted=1;
    strcpy(out,"Audio connection requested");
    return 0;
}
int bt_audio_active(void){return wanted || cid;}
void bt_audio_poll(const uint8_t *peer,int available,uint32_t now)
{
    if(!available){
        wanted=0;
        /* AVDTP gets its own link-release event from BTstack. */
    }
    if(!wanted && cid && !disconnecting){
        uint8_t e=a2dp_source_disconnect(cid);
        if(!e)disconnecting=1;
        else {error=e;clear_link();}
    }
    if(!wanted)return;
    if(!cid){
        uint8_t addr[6];memcpy(addr,peer,6);
        deadline=now+15000;
        error=a2dp_source_establish_stream(addr,&cid);
        if(error){wanted=0;clear_link();}
        return;
    }
    if(!opened){
        if((int32_t)(now-deadline)>=0){error=0xfe;wanted=0;}
        return;
    }
    if((start_pending || pause_pending) && (int32_t)(now-deadline)>=0){
        error=0xfe;wanted=0;return;
    }
    /* First PCM starts playback. Once playing, keep the media clock and
     * the sink transport alive for the lifetime of the open audio device.
     * Sparse effects must not repeatedly suspend and restart the sink.
     * After close, drain the queued PCM and receiver tail, then suspend. */
    if(!count && !tx_frames && (!streaming || !drain_needed())){
        credit=0;last_ms=now;
        if(streaming && !pause_pending && !pending &&
           (!retry_at || (int32_t)(now-retry_at)>=0)){
            pause_pending=1;deadline=now+15000;
            error=a2dp_source_pause_stream(cid,seid);
            if(error){pause_pending=0;retry_at=now+100;stalls++;}
        }
        return;
    }
    if(!streaming){
        if(!start_pending && !pause_pending){
            start_pending=1;deadline=now+15000;
            error=a2dp_source_start_stream(cid,seid);
            if(error){start_pending=0;wanted=0;}
        }
        return;
    }
    if(pause_pending)return;
    unsigned elapsed=last_ms?now-last_ms:0;
    last_ms=now;
    if(elapsed>30){elapsed=30;stalls++;}
    credit+=elapsed*rate;
    if(credit>rate*30u)credit=rate*30u;
    /* Coalesce two frames whenever the negotiated MTU permits. That fits
     * the same previous 220-byte limit and adds at most one SBC frame of
     * latency; the radio no longer handles a tiny packet every 2.7 ms. */
    if(!pending && (tx_frames || credit>=packet_frames*block_frames*1000u) &&
       (!retry_at || (int32_t)(now-retry_at)>=0)){
        pending=1;
        a2dp_source_stream_endpoint_request_can_send_now(cid,seid);
    }
}
