// rdstreamd.cpp
//
// Native Icecast streamer for Rivendell.
//
// Takes audio from JACK (normally Rivendell's playout ports), encodes it
// to MP3 and sends it to an Icecast server with libshout.  Intended for
// unattended stations: it reconnects on its own with backoff, never lets
// a slow network stall the JACK thread, and publishes its state to a
// status file that rdairplay's Stream Health tile reads.
//
// Configuration is read from the [Streamer] section of rd.conf.
//
//   This program is free software; you can redistribute it and/or modify
//   it under the terms of the GNU General Public License version 2 as
//   published by the Free Software Foundation.

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <fstream>
#include <map>
#include <string>

#include <jack/jack.h>
#include <jack/ringbuffer.h>
#include <lame/lame.h>
#include <shout/shout.h>

// The pre-2.4.6 setter names are kept on purpose: they work on every
// libshout shipped by the target distributions.
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

#define RDSTREAMD_VERSION "1.0"
#define RDSTREAMD_CONF_FILE "/etc/rd.conf"
#define RDSTREAMD_CHUNK_FRAMES 1152
#define RDSTREAMD_RING_SECONDS 8
#define RDSTREAMD_BACKOFF_MIN 2
#define RDSTREAMD_BACKOFF_MAX 30

//
// Configuration
//
struct Config {
  std::string host;
  int port;
  std::string mount;
  std::string user;
  std::string password;
  int bitrate;
  int out_rate;
  std::string name;
  std::string genre;
  std::string url;
  std::string description;
  bool is_public;
  std::string src_l;
  std::string src_r;
  std::string client_name;
  std::string status_file;
  std::string metadata_file;
};

static Config cfg;
static std::atomic<bool> run_flag(true);
static std::atomic<bool> jack_lost(false);

//
// Shared state (written by the encoder thread, read by the status writer)
//
static std::atomic<int> st_state(0);   // 0 starting, 1 connecting, 2 streaming
static std::atomic<unsigned long long> st_bytes(0);
static std::atomic<unsigned long long> st_dropped(0);
static std::atomic<unsigned> st_reconnects(0);
static std::atomic<unsigned> st_xruns(0);
static std::atomic<bool> st_jack_ports(false);
static std::atomic<time_t> st_since(0);
static std::string st_message;
static pthread_mutex_t st_mutex=PTHREAD_MUTEX_INITIALIZER;

static jack_client_t *jack_client=NULL;
static jack_port_t *in_l=NULL;
static jack_port_t *in_r=NULL;
static jack_ringbuffer_t *ring_l=NULL;
static jack_ringbuffer_t *ring_r=NULL;
static std::atomic<bool> flush_request(false);


static void SetMessage(const std::string &msg)
{
  pthread_mutex_lock(&st_mutex);
  st_message=msg;
  pthread_mutex_unlock(&st_mutex);
}


static std::string Trim(const std::string &s)
{
  size_t a=s.find_first_not_of(" \t\r\n");
  if(a==std::string::npos) {
    return "";
  }
  size_t b=s.find_last_not_of(" \t\r\n");
  return s.substr(a,b-a+1);
}


static std::string JsonEscape(const std::string &s)
{
  std::string r;
  for(size_t i=0;i<s.size();i++) {
    unsigned char c=s[i];
    if(c=='"'||c=='\\') {
      r+='\\';
      r+=c;
    }
    else if(c<0x20) {
      r+=' ';
    }
    else {
      r+=c;
    }
  }
  return r;
}


static bool LoadConfig(const char *path)
{
  std::ifstream f(path);
  if(!f) {
    return false;
  }
  std::map<std::string,std::string> kv;
  std::string line,section;
  while(std::getline(f,line)) {
    line=Trim(line);
    if(line.empty()||line[0]==';'||line[0]=='#') {
      continue;
    }
    if(line[0]=='[') {
      size_t e=line.find(']');
      section=(e==std::string::npos)?"":line.substr(1,e-1);
      continue;
    }
    if(section!="Streamer") {
      continue;
    }
    size_t eq=line.find('=');
    if(eq==std::string::npos) {
      continue;
    }
    kv[Trim(line.substr(0,eq))]=Trim(line.substr(eq+1));
  }
  cfg.host=kv.count("Host")?kv["Host"]:"";
  cfg.port=kv.count("Port")?atoi(kv["Port"].c_str()):8000;
  cfg.mount=kv.count("Mount")?kv["Mount"]:"/stream";
  if(cfg.mount.empty()||cfg.mount[0]!='/') {
    cfg.mount="/"+cfg.mount;
  }
  cfg.user=kv.count("User")?kv["User"]:"source";
  cfg.password=kv.count("Password")?kv["Password"]:"";
  cfg.bitrate=kv.count("Bitrate")?atoi(kv["Bitrate"].c_str()):128;
  cfg.out_rate=kv.count("SampleRate")?atoi(kv["SampleRate"].c_str()):44100;
  cfg.name=kv.count("Name")?kv["Name"]:"Rivendell";
  cfg.genre=kv.count("Genre")?kv["Genre"]:"";
  cfg.url=kv.count("Url")?kv["Url"]:"";
  cfg.description=kv.count("Description")?kv["Description"]:"";
  cfg.is_public=kv.count("Public")&&(kv["Public"]=="Yes"||kv["Public"]=="1");
  cfg.src_l=kv.count("SourceL")?kv["SourceL"]:"rivendell_0:playout_0L";
  cfg.src_r=kv.count("SourceR")?kv["SourceR"]:"rivendell_0:playout_0R";
  cfg.client_name=kv.count("JackName")?kv["JackName"]:"rdstreamd";
  cfg.status_file=kv.count("StatusFile")?kv["StatusFile"]:"/run/rdstreamd/status.json";
  cfg.metadata_file=kv.count("MetadataFile")?kv["MetadataFile"]:"";
  return !cfg.host.empty();
}


//
// JACK
//
static int JackProcess(jack_nframes_t nframes,void *arg)
{
  float *l=(float *)jack_port_get_buffer(in_l,nframes);
  float *r=(float *)jack_port_get_buffer(in_r,nframes);
  size_t bytes=nframes*sizeof(float);
  if((jack_ringbuffer_write_space(ring_l)<bytes)||
     (jack_ringbuffer_write_space(ring_r)<bytes)) {
    if(st_state==2) {
      st_dropped+=nframes;   // overrun while streaming is a real fault
    }
    return 0;       // never block the realtime thread
  }
  jack_ringbuffer_write(ring_l,(const char *)l,bytes);
  jack_ringbuffer_write(ring_r,(const char *)r,bytes);
  return 0;
}


static int JackXrun(void *arg)
{
  st_xruns++;
  return 0;
}


static void JackShutdown(void *arg)
{
  jack_lost=true;
  run_flag=false;
}


static void ConnectPorts()
{
  int rl=jack_connect(jack_client,cfg.src_l.c_str(),jack_port_name(in_l));
  int rr=jack_connect(jack_client,cfg.src_r.c_str(),jack_port_name(in_r));
  st_jack_ports=((rl==0||rl==EEXIST)&&(rr==0||rr==EEXIST));
}


//
// Streaming
//
static shout_t *OpenShout()
{
  shout_t *s=shout_new();
  if(s==NULL) {
    return NULL;
  }
  if((shout_set_host(s,cfg.host.c_str())!=SHOUTERR_SUCCESS)||
     (shout_set_protocol(s,SHOUT_PROTOCOL_HTTP)!=SHOUTERR_SUCCESS)||
     (shout_set_port(s,cfg.port)!=SHOUTERR_SUCCESS)||
     (shout_set_password(s,cfg.password.c_str())!=SHOUTERR_SUCCESS)||
     (shout_set_mount(s,cfg.mount.c_str())!=SHOUTERR_SUCCESS)||
     (shout_set_user(s,cfg.user.c_str())!=SHOUTERR_SUCCESS)||
     (shout_set_format(s,SHOUT_FORMAT_MP3)!=SHOUTERR_SUCCESS)||
     (shout_set_name(s,cfg.name.c_str())!=SHOUTERR_SUCCESS)||
     (shout_set_public(s,cfg.is_public?1:0)!=SHOUTERR_SUCCESS)) {
    shout_free(s);
    return NULL;
  }
  if(!cfg.genre.empty()) {
    shout_set_genre(s,cfg.genre.c_str());
  }
  if(!cfg.url.empty()) {
    shout_set_url(s,cfg.url.c_str());
  }
  if(!cfg.description.empty()) {
    shout_set_description(s,cfg.description.c_str());
  }
  char br[32];
  snprintf(br,sizeof(br),"%d",cfg.bitrate);
  shout_set_audio_info(s,SHOUT_AI_BITRATE,br);
  return s;
}


static lame_t OpenLame(int in_rate)
{
  lame_t g=lame_init();
  lame_set_num_channels(g,2);
  lame_set_in_samplerate(g,in_rate);
  lame_set_out_samplerate(g,cfg.out_rate);
  lame_set_brate(g,cfg.bitrate);
  lame_set_VBR(g,vbr_off);
  lame_set_mode(g,JOINT_STEREO);
  lame_set_quality(g,3);
  lame_set_bWriteVbrTag(g,0);
  if(lame_init_params(g)<0) {
    lame_close(g);
    return NULL;
  }
  return g;
}


static void SendMetadata(shout_t *s,std::string *last)
{
  if(cfg.metadata_file.empty()) {
    return;
  }
  std::ifstream f(cfg.metadata_file.c_str());
  std::string text;
  if(f) {
    std::getline(f,text);
  }
  text=Trim(text);
  if(text.empty()||(text==*last)) {
    return;
  }
  shout_metadata_t *m=shout_metadata_new();
  if(m==NULL) {
    return;
  }
  if(shout_metadata_add(m,"song",text.c_str())!=SHOUTERR_SUCCESS) {
    shout_metadata_free(m);
    return;
  }
  if(shout_set_metadata(s,m)==SHOUTERR_SUCCESS) {
    *last=text;
  }
  shout_metadata_free(m);
}


static void Sleep(int ms)
{
  struct timespec ts;
  ts.tv_sec=ms/1000;
  ts.tv_nsec=(ms%1000)*1000000L;
  nanosleep(&ts,NULL);
}


static void DrainRings()
{
  jack_ringbuffer_read_advance(ring_l,jack_ringbuffer_read_space(ring_l));
  jack_ringbuffer_read_advance(ring_r,jack_ringbuffer_read_space(ring_r));
}


static void *EncoderThread(void *arg)
{
  int in_rate=(int)jack_get_sample_rate(jack_client);
  lame_t gf=OpenLame(in_rate);
  if(gf==NULL) {
    SetMessage("LAME initialization failed");
    syslog(LOG_ERR,"LAME initialization failed");
    run_flag=false;
    return NULL;
  }
  float l[RDSTREAMD_CHUNK_FRAMES];
  float r[RDSTREAMD_CHUNK_FRAMES];
  unsigned char mp3[RDSTREAMD_CHUNK_FRAMES*5/4+7200];
  int backoff=RDSTREAMD_BACKOFF_MIN;

  while(run_flag) {
    //
    // Connect
    //
    st_state=1;
    shout_t *s=OpenShout();
    if(s==NULL) {
      SetMessage("Unable to configure libshout");
      Sleep(1000);
      continue;
    }
    int err=shout_open(s);
    if(err!=SHOUTERR_SUCCESS) {
      std::string m=std::string("Connect failed: ")+shout_get_error(s);
      SetMessage(m);
      syslog(LOG_WARNING,"%s (retry in %d s)",m.c_str(),backoff);
      shout_free(s);
      for(int i=0;(i<backoff*10)&&run_flag;i++) {
	DrainRings();   // stay live while down
	Sleep(100);
      }
      backoff=(backoff*2>RDSTREAMD_BACKOFF_MAX)?RDSTREAMD_BACKOFF_MAX:backoff*2;
      st_reconnects++;
      continue;
    }
    backoff=RDSTREAMD_BACKOFF_MIN;
    st_state=2;
    st_since=time(NULL);
    SetMessage("");
    syslog(LOG_INFO,"streaming to %s:%d%s",cfg.host.c_str(),cfg.port,
	   cfg.mount.c_str());
    DrainRings();   // start live, not delayed by the time we were down
    std::string last_meta;
    time_t meta_check=0;

    //
    // Encode and send
    //
    while(run_flag) {
      size_t need=RDSTREAMD_CHUNK_FRAMES*sizeof(float);
      if((jack_ringbuffer_read_space(ring_l)<need)||
	 (jack_ringbuffer_read_space(ring_r)<need)) {
	Sleep(5);
	continue;
      }
      jack_ringbuffer_read(ring_l,(char *)l,need);
      jack_ringbuffer_read(ring_r,(char *)r,need);
      int n=lame_encode_buffer_ieee_float(gf,l,r,RDSTREAMD_CHUNK_FRAMES,
					  mp3,sizeof(mp3));
      if(n>0) {
	if(shout_send(s,mp3,n)!=SHOUTERR_SUCCESS) {
	  std::string m=std::string("Connection lost: ")+shout_get_error(s);
	  SetMessage(m);
	  syslog(LOG_WARNING,"%s",m.c_str());
	  st_reconnects++;
	  break;
	}
	st_bytes+=n;
      }
      time_t now=time(NULL);
      if(now!=meta_check) {
	meta_check=now;
	SendMetadata(s,&last_meta);
      }
    }
    shout_close(s);
    shout_free(s);
  }
  lame_close(gf);
  return NULL;
}


//
// Status file
//
static void WriteStatus()
{
  static const char *names[]={"starting","connecting","streaming"};
  std::string tmp=cfg.status_file+".tmp";
  FILE *f=fopen(tmp.c_str(),"w");
  if(f==NULL) {
    return;
  }
  pthread_mutex_lock(&st_mutex);
  std::string msg=st_message;
  pthread_mutex_unlock(&st_mutex);
  time_t up=0;
  if((st_state==2)&&(st_since>0)) {
    up=time(NULL)-st_since;
  }
  fprintf(f,"{\"version\":\"%s\",\"time\":%ld,\"state\":\"%s\","
	  "\"message\":\"%s\",\"server\":\"%s:%d%s\",\"bitrate\":%d,"
	  "\"uptime\":%ld,\"bytes\":%llu,\"reconnects\":%u,"
	  "\"dropped_frames\":%llu,\"xruns\":%u,\"jack_connected\":%s}\n",
	  RDSTREAMD_VERSION,(long)time(NULL),names[st_state.load()],
	  JsonEscape(msg).c_str(),JsonEscape(cfg.host).c_str(),cfg.port,
	  JsonEscape(cfg.mount).c_str(),cfg.bitrate,(long)up,
	  (unsigned long long)st_bytes.load(),st_reconnects.load(),
	  (unsigned long long)st_dropped.load(),st_xruns.load(),
	  st_jack_ports?"true":"false");
  fclose(f);
  chmod(tmp.c_str(),0644);
  rename(tmp.c_str(),cfg.status_file.c_str());
}


static void SigHandler(int sig)
{
  run_flag=false;
}


int main(int argc,char *argv[])
{
  const char *conf=RDSTREAMD_CONF_FILE;
  if(argc>1) {
    conf=argv[1];
  }
  openlog("rdstreamd",LOG_PID,LOG_DAEMON);
  if(!LoadConfig(conf)) {
    fprintf(stderr,"rdstreamd: no usable [Streamer] section (Host=) in %s\n",
	    conf);
    syslog(LOG_ERR,"no usable [Streamer] section in %s",conf);
    return 2;
  }
  signal(SIGINT,SigHandler);
  signal(SIGTERM,SigHandler);
  signal(SIGPIPE,SIG_IGN);

  //
  // JACK
  //
  jack_status_t status;
  jack_client=jack_client_open(cfg.client_name.c_str(),JackNoStartServer,
			       &status);
  if(jack_client==NULL) {
    fprintf(stderr,"rdstreamd: unable to connect to JACK\n");
    syslog(LOG_ERR,"unable to connect to JACK");
    return 1;
  }
  size_t ring_bytes=jack_get_sample_rate(jack_client)*sizeof(float)*
    RDSTREAMD_RING_SECONDS;
  ring_l=jack_ringbuffer_create(ring_bytes);
  ring_r=jack_ringbuffer_create(ring_bytes);
  in_l=jack_port_register(jack_client,"in_L",JACK_DEFAULT_AUDIO_TYPE,
			  JackPortIsInput,0);
  in_r=jack_port_register(jack_client,"in_R",JACK_DEFAULT_AUDIO_TYPE,
			  JackPortIsInput,0);
  jack_set_process_callback(jack_client,JackProcess,NULL);
  jack_set_xrun_callback(jack_client,JackXrun,NULL);
  jack_on_shutdown(jack_client,JackShutdown,NULL);
  if(jack_activate(jack_client)!=0) {
    fprintf(stderr,"rdstreamd: unable to activate JACK client\n");
    return 1;
  }

  pthread_t th;
  pthread_create(&th,NULL,EncoderThread,NULL);

  //
  // Supervision loop: keep JACK ports wired and the status file fresh
  //
  int tick=0;
  while(run_flag) {
    if((tick%4)==0) {
      ConnectPorts();
    }
    WriteStatus();
    Sleep(500);
    tick++;
  }
  pthread_join(th,NULL);
  WriteStatus();
  if(!jack_lost) {
    jack_client_close(jack_client);
  }
  syslog(LOG_INFO,"exiting%s",jack_lost?" (JACK server lost)":"");
  return jack_lost?1:0;
}
