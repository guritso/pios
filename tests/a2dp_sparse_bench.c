/* Protocol-boundary fixture: real Bluedroid SBC, decoded by independent
 * libsbc, no radio or speaker used. All PCM fixtures are silent. */
#include <assert.h>
#include <sbc/sbc.h>
#include <time.h>
#ifndef A2DP_IMPL
#define A2DP_IMPL "net/pan/a2dp_audio.c"
#endif
#include A2DP_IMPL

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
    assert(payload[1]==0x9c && size==1+n*frame_bytes);
    expected_ts+=128*n;
    sent++;return 0;
}
void btstack_assert_failed(const char *file,uint16_t line)
{fprintf(stderr,"assert %s:%u\n",file,line);abort();}

static void emit(unsigned sub)
{
    uint8_t p[18]={HCI_EVENT_A2DP_META,16,sub,7,0,1};
    if(sub==A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION){
        p[9]=0x80;p[10]=0xbb; /* 48000 */
        p[11]=AVDTP_CHANNEL_MODE_JOINT_STEREO;p[12]=2;p[13]=16;p[14]=8;
        p[15]=1;p[16]=2;p[17]=32;
    }
    callback(HCI_EVENT_PACKET,0,p,sizeof p);
}

int main(int argc,char **argv)
{
    char out[MSG];uint8_t peer[6]={1};static int16_t zeros[2048];
    unsigned continuous=argc>1 && !strcmp(argv[1],"continuous");
    /* Non-audible in-memory numerical sentinels force real codec work,
     * with no access to speakers or radio. */
    if(argc>2){zeros[0]=1234;zeros[29]=-2345;zeros[127]=314;zeros[319]=-412;}
    (void)argv;
    assert(bt_audio_init());
    assert(bt_audio_control(BT_OP_AUDIO_ON,1,out)==0);
    bt_audio_poll(peer,1,1);
    emit(A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED);
    emit(A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION);
    emit(A2DP_SUBEVENT_STREAM_ESTABLISHED);
    assert(bt_pcm_open(1)==0);
    unsigned acknowledged_starts=0,acknowledged_pauses=0;
    clock_t begin=clock();
    for(unsigned now=2;now<140002;now++){
        if(continuous){
            if((now-2)%40==0)assert(bt_pcm_write(zeros,640)==640);
        }else if((now-2)%2692==0)assert(bt_pcm_write(zeros,1600)==1600);
        bt_audio_poll(peer,1,now);
        if(start_count!=(int)acknowledged_starts){
            acknowledged_starts=start_count;emit(A2DP_SUBEVENT_STREAM_STARTED);
        }
        if(pause_count!=(int)acknowledged_pauses){
            acknowledged_pauses=pause_count;emit(A2DP_SUBEVENT_STREAM_SUSPENDED);
        }
        if(pending)emit(A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW);
    }
    clock_t end=clock();
    printf("%s packets=%u bytes=%u frames=%u input_frames=%u underruns=%u starts=%d pauses=%d queued=%u host_cpu_s=%.3f\n",
        continuous?"continuous":"sparse",packets,bytes_sent,expected_ts/128,frames_in,underruns,start_count,pause_count,count,(double)(end-begin)/CLOCKS_PER_SEC);
#ifdef OPTIMIZED
    printf("encoder_calls=%u cached_frames=%u\n",encoded_frames,reused_frames);
#endif
    return 0;
}
