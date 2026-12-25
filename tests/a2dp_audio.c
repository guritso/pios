/* Protocol-boundary fixture: real Bluedroid SBC, decoded by independent
 * libsbc, no radio or speaker used. All PCM fixtures are silent. */
#include <assert.h>
#include <sbc/sbc.h>
#include "net/pan/a2dp_audio.c"

unsigned audio_pcm_gain=32768;
static avdtp_stream_endpoint_t endpoint;
static btstack_packet_handler_t callback;
static int sent, requests, connect_count, close_count, start_count, pause_count, fail_send;
static uint32_t expected_ts;
static sbc_t decoder;

void a2dp_source_init(void){}
void a2dp_source_register_packet_handler(btstack_packet_handler_t cb){callback=cb;}
avdtp_stream_endpoint_t *a2dp_source_create_stream_endpoint(avdtp_media_type_t type,
    avdtp_media_codec_type_t codec, const uint8_t *caps,uint16_t n,uint8_t *conf,uint16_t cn)
{
    (void)conf;assert(type==AVDTP_AUDIO && codec==AVDTP_CODEC_SBC && n==4 && cn==4);
    assert(caps[0]==0x33 && caps[1]==0x15 && caps[2]==2 && caps[3]==32);
    return &endpoint;
}
uint8_t avdtp_stream_endpoint_seid(avdtp_stream_endpoint_t *ep){assert(ep==&endpoint);return 1;}
void sdp_init(void){}
uint32_t sdp_create_service_record_handle(void){return 1;}
void a2dp_source_create_sdp_record(uint8_t *buffer,uint32_t h,uint16_t features,
    const char *name,const char *provider)
{(void)features;assert(h==1 && name && provider);buffer[0]=0;}
uint32_t de_get_len(const uint8_t *buffer){(void)buffer;return 1;}
uint8_t sdp_register_service(const uint8_t *buffer){(void)buffer;return 0;}
uint8_t a2dp_source_establish_stream(bd_addr_t addr,uint16_t *c)
{assert(addr[0]==1);connect_count++;*c=7;return 0;}
uint8_t a2dp_source_disconnect(uint16_t c){assert(c==7);close_count++;return 0;}
uint8_t a2dp_source_start_stream(uint16_t c,uint8_t s){assert(c==7&&s==1);start_count++;return 0;}
uint8_t a2dp_source_pause_stream(uint16_t c,uint8_t s){assert(c==7&&s==1);pause_count++;return 0;}
int a2dp_max_media_payload_size(uint16_t c,uint8_t s){assert(c==7&&s==1);return 220;}
void a2dp_source_stream_endpoint_request_can_send_now(uint16_t c,uint8_t s)
{assert(c==7&&s==1);requests++;}
uint8_t a2dp_source_stream_send_media_payload_rtp(uint16_t c,uint8_t s,uint8_t marker,
    uint32_t ts,uint8_t *payload,uint16_t size)
{
    assert(c==7&&s==1&&!marker&&ts==expected_ts&&size<=220);
    if(fail_send){fail_send=0;return 1;}
    unsigned n=payload[0];
    assert(n==1 || n==2);
    unsigned pos=1;
    for(unsigned i=0;i<n;i++){
        uint8_t output[512];size_t written=0;
        assert(payload[pos]==0x9c);
        ssize_t used=sbc_decode(&decoder,payload+pos,size-pos,output,sizeof output,&written);
        assert(used>0 && written==512);
        for(unsigned j=0;j<written;j++)assert(output[j]==0);
        pos+=used;
        expected_ts+=128;
    }
    assert(pos==size);sent++;return 0;
}
void btstack_assert_failed(const char *file,uint16_t line)
{fprintf(stderr,"assert %s:%u\n",file,line);abort();}

static void emit(unsigned sub)
{
    uint8_t p[18]={HCI_EVENT_A2DP_META,16,sub,7,0,1};
    if(sub==A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION){
        p[9]=0x44;p[10]=0xac; /* 44100 */
        p[11]=AVDTP_CHANNEL_MODE_JOINT_STEREO;p[12]=2;p[13]=16;p[14]=8;
        p[15]=1;p[16]=2;p[17]=32;
    }
    callback(HCI_EVENT_PACKET,0,p,sizeof p);
}
static void tick(uint32_t now)
{
    uint8_t peer[6]={1};
    bt_audio_poll(peer,1,now);
    if(pending)emit(A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW);
}
/* Numeric codec test vectors, never transmitted or played. Compare every
 * encoded byte (including subsequent nonzero data) with the real encoder. */
static void cache_equivalence(void)
{
    static uint8_t reference[120][77], output[77];
    static int16_t input[256];
    for(unsigned mode_i=0;mode_i<2;mode_i++)
    for(unsigned r_i=0;r_i<2;r_i++)
    for(unsigned pool=2;pool<=32;pool+=15){
        int mode=mode_i?SBC_CHANNEL_MODE_JOINT_STEREO:SBC_CHANNEL_MODE_STEREO;
        rate=in_rate=r_i?48000:44100;frame_bytes=12+2*pool+mode_i;
        block_frames=128;fraction_scale=(1u<<31)/rate;drain_frames=rate/4;in_channels=2;
        for(unsigned pass=0;pass<2;pass++){
            btstack_sbc_encoder_init(&encoder,SBC_MODE_STANDARD,16,8,SBC_ALLOCATION_METHOD_LOUDNESS,rate,pool,mode);
            silence_run=gap_frames=phase=head=count=0;
            for(unsigned j=0;j<120;j++){
                memset(input,0,sizeof input);
                if(j==0||j==47||j==119){input[0]=1234;input[1]=-2345;input[248]=314;input[255]=-412;}
                if(!pass){
                    btstack_sbc_encoder_process_data(input);
                    assert(btstack_sbc_encoder_sbc_buffer_length()==frame_bytes);
                    memcpy(reference[j],btstack_sbc_encoder_sbc_buffer(),frame_bytes);
                }else{
                    head=phase=0;count=128;memcpy(queue,input,sizeof input);
                    assert(encode_frame(output));
                    assert(!memcmp(reference[j],output,frame_bytes));
                }
            }
        }
    }
    puts("PASS cache equivalence, 12 stereo/rate/bitpool configurations, 1440 frames");
}
int main(void)
{
    char out[MSG];uint8_t peer[6]={1}; static int16_t zeros[4096];
    assert(sbc_init(&decoder,0)==0);
    assert(bt_audio_init());
    assert(bt_pcm_open(1)==-ENODEV_);
    assert(bt_audio_control(BT_OP_AUDIO_ON,0,out)==-ENETDOWN_);
    assert(bt_audio_control(BT_OP_AUDIO_ON,1,out)==0);
    bt_audio_poll(peer,1,1);assert(connect_count==1&&cid==7);
    emit(A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED);
    emit(A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION);
    assert(configured&&rate==44100&&frame_bytes==77&&block_frames==128);
    emit(A2DP_SUBEVENT_STREAM_ESTABLISHED);assert(opened&&!start_count);
    assert(bt_pcm_open(1)==0&&bt_pcm_open(2)==-EBUSY_);
    assert(bt_pcm_set_rate(2,16000)==-EBADF_);
    assert(bt_pcm_write(zeros,1)==-EINVAL_);
    for(unsigned t=2;t<1000;t++)tick(t);
    assert(!start_count&&!sent&&!requests);
    assert(bt_pcm_write(zeros,sizeof zeros)==4096);
    bt_audio_poll(peer,1,2);assert(start_count==1);
    emit(A2DP_SUBEVENT_STREAM_STARTED);assert(streaming);
    assert(bt_pcm_write(zeros,2)==-EAGAIN_);
    assert(bt_pcm_set_channels(1,2)==-EBUSY_);
    for(unsigned now=10;now<=100;now++){
        bt_audio_poll(peer,1,now);
        if(pending)emit(A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW);
    }
    assert(sent>10 && requests==sent && expected_ts>3000);
    assert(count<2048&&packets==(unsigned)sent&&underruns==0);
    assert(bt_audio_control(BT_OP_AUDIO_STATUS,1,out)==0);
    puts(out);
    bt_pcm_close();assert(bt_pcm_open(2)==-EBUSY_);
    unsigned now=101;
    while(count && now<400){
        bt_audio_poll(peer,1,now++);
        if(pending)emit(A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW);
    }
    assert(!count&&bt_pcm_open(2)==0);
    assert(bt_pcm_set_channels(2,2)==0&&bt_pcm_set_rate(2,48000)==0);
    for(;now<1000;now++)tick(now);
    assert(pause_count==0&&streaming&&gap_frames>=drain_frames);
    unsigned playing_packets=packets, playing_encodes=encoded_frames;
    for(;now<1120;now++)tick(now);
    assert(packets>playing_packets&&encoded_frames==playing_encodes);
    assert(bt_pcm_write(zeros,512)==512);
    for(;now<1200;now++)tick(now);
    assert(!count&&start_count==1&&pause_count==0&&streaming);
    bt_pcm_close();
    for(;now<1600;now++)tick(now);
    assert(pause_count==1&&pause_pending&&gap_frames>=drain_frames);
    unsigned quiet_packets=packets, quiet_encodes=encoded_frames, quiet_requests=requests;
    assert(bt_pcm_open(2)==0&&bt_pcm_set_channels(2,2)==0&&bt_pcm_set_rate(2,48000)==0);
    assert(bt_pcm_write(zeros,512)==512); /* write while suspend pending */
    for(;now<1720;now++)tick(now);
    assert(count==128&&packets==quiet_packets&&encoded_frames==quiet_encodes);
    emit(A2DP_SUBEVENT_STREAM_SUSPENDED);
    tick(now++);
    assert(start_count==2&&start_pending&&count==128);
    emit(A2DP_SUBEVENT_STREAM_STARTED);
    fail_send=1;
    for(;now<1750;now++)tick(now);
    assert(!fail_send&&stalls>=1&&count==0&&packets>quiet_packets);
    assert(requests>quiet_requests);
    for(;now<2000;now++)tick(now);
    assert(pause_count==1&&streaming);
    bt_pcm_close();
    for(;now<2350;now++)tick(now);
    assert(pause_count==2&&pause_pending);
    emit(A2DP_SUBEVENT_STREAM_SUSPENDED);
    quiet_packets=packets;quiet_encodes=encoded_frames;quiet_requests=requests;
    for(;now<3000;now++)tick(now);
    assert(packets==quiet_packets&&encoded_frames==quiet_encodes&&requests==quiet_requests);
    puts("PASS continuous media clock for sparse PCM, exact cached silence, drain on close, restart, send retry, no traffic after close");
    assert(bt_pcm_open(2)==0&&bt_pcm_set_channels(2,2)==0);
    assert(bt_pcm_write(zeros,2)==-EINVAL_&&bt_pcm_write(zeros,4)==4);
    /* Mute discards stale unsent PCM, including retry packet data, and
       keeps the negotiated session. Validate before any encoder call. */
    assert(count==1 && bt_pcm_busy());
    unsigned owner_before=owner, ts_before=timestamp;
    bt_pcm_mute(1);
    assert(muted && !count && !tx_frames && !phase && owner==owner_before && opened && timestamp==ts_before);
    assert(bt_pcm_write(zeros,512)==512 && !count);
    bt_pcm_mute(0);
    assert(!muted && bt_pcm_write(zeros,4)==4 && count==1);
    puts("PASS A2DP mute: queued input discarded without restarting connection or timestamp");
    assert(bt_audio_control(BT_OP_AUDIO_OFF,1,out)==0);
    bt_audio_poll(peer,1,now+1);assert(close_count==1);
    emit(A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED);
    assert(!bt_audio_active()&&bt_pcm_write(zeros,4)==-ENETDOWN_);
    bt_pcm_close();assert(bt_pcm_open(3)==-ENODEV_);
    sbc_finish(&decoder);
    cache_equivalence();
    /* Output gain changes queued values at consumption, without changing
     * sample count, channels, phase or RTP timing; numeric sentinels only. */
    in_rate=rate=48000;in_channels=2;phase=0;head=Q_FRAMES-1;count=2;
    queue[head][0]=-32768;queue[head][1]=32767;queue[0][0]=-1000;queue[0][1]=1000;
    audio_pcm_gain=16384;
    assert(render(2)&&!count&&head==1);
    assert(pcm[0]==-16384&&pcm[1]==16383&&pcm[2]==-500&&pcm[3]==500);
    head=0;count=1;queue[0][0]=1000;queue[0][1]=-1000;audio_pcm_gain=0;
    assert(!render(1)&&!count&&pcm[0]==0&&pcm[1]==0);
    audio_pcm_gain=32768;
    puts("PASS output gain on queued PCM, exact rate, ring wrap and zero volume");
    puts("PASS source state, PCM ownership/backpressure, real SBC decode, timestamps and release");
    return 0;
}
