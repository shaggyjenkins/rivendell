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
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <fstream>
#include <map>
#include <string>
#include <vector>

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
  std::string pad_host;
  int pad_port;
  std::string pad_format;
  std::string pad_fallback;
  bool fold_titles;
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
static std::string cur_title;                 // guarded by st_mutex
static std::atomic<unsigned> title_serial(0); // bumped whenever cur_title changes
static std::atomic<bool> st_pad_connected(false);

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
  cfg.pad_host=kv.count("PadHost")?kv["PadHost"]:"127.0.0.1";
  cfg.pad_port=kv.count("PadPort")?atoi(kv["PadPort"].c_str()):34289;
  cfg.pad_format=kv.count("PadFormat")?kv["PadFormat"]:"%a - %t";
  cfg.pad_fallback=kv.count("PadFallback")?kv["PadFallback"]:"";
  cfg.fold_titles=!(kv.count("MetadataFold")&&
		    (kv["MetadataFold"]=="No"||kv["MetadataFold"]=="0"));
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


static void Sleep(int ms)
{
  struct timespec ts;
  ts.tv_sec=ms/1000;
  ts.tv_nsec=(ms%1000)*1000000L;
  nanosleep(&ts,NULL);
}


//
// Song titles travel through Icecast 2.x as Latin-1.  Characters outside
// that set (the Hawaiian okina, macron vowels, curly quotes) would show up
// to listeners as '&#699;'-style junk, so fold them to plain equivalents.
//
static std::string FoldTitle(const std::string &in)
{
  std::string out;
  for(size_t i=0;i<in.size();) {
    unsigned char c=in[i];
    unsigned cp=c;
    size_t len=1;
    if((c>=0xC0)&&(c<0xE0)&&(i+1<in.size())) {
      cp=((c&0x1F)<<6)|(in[i+1]&0x3F);
      len=2;
    }
    else if((c>=0xE0)&&(c<0xF0)&&(i+2<in.size())) {
      cp=((c&0x0F)<<12)|((in[i+1]&0x3F)<<6)|(in[i+2]&0x3F);
      len=3;
    }
    else if((c>=0xF0)&&(i+3<in.size())) {
      cp=((c&0x07)<<18)|((in[i+1]&0x3F)<<12)|((in[i+2]&0x3F)<<6)|
	(in[i+3]&0x3F);
      len=4;
    }
    const char *rep=NULL;
    switch(cp) {
    case 0x02BB: case 0x02BC: case 0x2018: case 0x2019: case 0x2032:
      rep="'"; break;
    case 0x201C: case 0x201D: rep="\""; break;
    case 0x2013: case 0x2014: rep="-"; break;
    case 0x2026: rep="..."; break;
    case 0x0100: case 0x0101: rep=(cp==0x0100)?"A":"a"; break;
    case 0x0112: case 0x0113: rep=(cp==0x0112)?"E":"e"; break;
    case 0x012A: case 0x012B: rep=(cp==0x012A)?"I":"i"; break;
    case 0x014C: case 0x014D: rep=(cp==0x014C)?"O":"o"; break;
    case 0x016A: case 0x016B: rep=(cp==0x016A)?"U":"u"; break;
    }
    if(rep!=NULL) {
      out+=rep;
    }
    else {
      out.append(in,i,len);
    }
    i+=len;
  }
  return out;
}


static void SetTitle(const std::string &title)
{
  std::string t=cfg.fold_titles?FoldTitle(title):title;
  pthread_mutex_lock(&st_mutex);
  if(t!=cur_title) {
    cur_title=t;
    title_serial++;
  }
  pthread_mutex_unlock(&st_mutex);
}


static std::string GetTitle()
{
  pthread_mutex_lock(&st_mutex);
  std::string ret=cur_title;
  pthread_mutex_unlock(&st_mutex);
  return ret;
}


static bool SendTitle(shout_t *s,const std::string &text)
{
  shout_metadata_t *m=shout_metadata_new();
  if(m==NULL) {
    return false;
  }
  //
  // Tell the server the text is UTF-8, otherwise Icecast assumes
  // Latin-1 and mangles names like 'Hawai\xCA\xBBi'.
  //
  bool ok=(shout_metadata_add(m,"charset","UTF-8")==SHOUTERR_SUCCESS)&&
    (shout_metadata_add(m,"song",text.c_str())==SHOUTERR_SUCCESS)&&
    (shout_set_metadata(s,m)==SHOUTERR_SUCCESS);
  shout_metadata_free(m);
  return ok;
}


//
// Minimal JSON reader: just enough for Rivendell's PAD documents.
//
struct JVal {
  enum Type {Null,Bool,Num,Str,Obj,Arr} type;
  std::string str;
  std::map<std::string,JVal> obj;
  JVal() : type(Null) {}
};

static void JSkip(const std::string &s,size_t *i)
{
  while((*i<s.size())&&(strchr(" \t\r\n",s[*i])!=NULL)) {
    (*i)++;
  }
}

static void JUtf8(std::string *out,unsigned cp)
{
  if(cp<0x80) {
    *out+=(char)cp;
  }
  else if(cp<0x800) {
    *out+=(char)(0xC0|(cp>>6));
    *out+=(char)(0x80|(cp&0x3F));
  }
  else if(cp<0x10000) {
    *out+=(char)(0xE0|(cp>>12));
    *out+=(char)(0x80|((cp>>6)&0x3F));
    *out+=(char)(0x80|(cp&0x3F));
  }
  else {
    *out+=(char)(0xF0|(cp>>18));
    *out+=(char)(0x80|((cp>>12)&0x3F));
    *out+=(char)(0x80|((cp>>6)&0x3F));
    *out+=(char)(0x80|(cp&0x3F));
  }
}

static bool JString(const std::string &s,size_t *i,std::string *out)
{
  if((*i>=s.size())||(s[*i]!='"')) {
    return false;
  }
  (*i)++;
  out->clear();
  while(*i<s.size()) {
    char c=s[(*i)++];
    if(c=='"') {
      return true;
    }
    if(c!='\\') {
      *out+=c;
      continue;
    }
    if(*i>=s.size()) {
      return false;
    }
    c=s[(*i)++];
    switch(c) {
    case 'n': *out+='\n'; break;
    case 't': *out+='\t'; break;
    case 'r': *out+='\r'; break;
    case 'b': *out+='\b'; break;
    case 'f': *out+='\f'; break;
    case 'u': {
      if(*i+4>s.size()) {
	return false;
      }
      unsigned cp=strtoul(s.substr(*i,4).c_str(),NULL,16);
      *i+=4;
      if((cp>=0xD800)&&(cp<0xDC00)&&(*i+6<=s.size())&&(s[*i]=='\\')&&
	 (s[*i+1]=='u')) {
	unsigned lo=strtoul(s.substr(*i+2,4).c_str(),NULL,16);
	if((lo>=0xDC00)&&(lo<0xE000)) {
	  cp=0x10000+((cp-0xD800)<<10)+(lo-0xDC00);
	  *i+=6;
	}
      }
      JUtf8(out,cp);
      break;
    }
    default: *out+=c; break;   // \" \\ \/
    }
  }
  return false;
}

static bool JParse(const std::string &s,size_t *i,JVal *v,int depth=0)
{
  if(depth>16) {
    return false;
  }
  JSkip(s,i);
  if(*i>=s.size()) {
    return false;
  }
  char c=s[*i];
  if(c=='{') {
    v->type=JVal::Obj;
    (*i)++;
    JSkip(s,i);
    if((*i<s.size())&&(s[*i]=='}')) {
      (*i)++;
      return true;
    }
    while(*i<s.size()) {
      JSkip(s,i);
      std::string key;
      if(!JString(s,i,&key)) {
	return false;
      }
      JSkip(s,i);
      if((*i>=s.size())||(s[(*i)++]!=':')) {
	return false;
      }
      JVal child;
      if(!JParse(s,i,&child,depth+1)) {
	return false;
      }
      v->obj[key]=child;
      JSkip(s,i);
      if(*i>=s.size()) {
	return false;
      }
      if(s[*i]==',') {
	(*i)++;
	continue;
      }
      if(s[*i]=='}') {
	(*i)++;
	return true;
      }
      return false;
    }
    return false;
  }
  if(c=='[') {
    v->type=JVal::Arr;
    (*i)++;
    while(*i<s.size()) {
      JSkip(s,i);
      if(s[*i]==']') {
	(*i)++;
	return true;
      }
      JVal child;
      if(!JParse(s,i,&child,depth+1)) {
	return false;
      }
      JSkip(s,i);
      if((*i<s.size())&&(s[*i]==',')) {
	(*i)++;
      }
    }
    return false;
  }
  if(c=='"') {
    v->type=JVal::Str;
    return JString(s,i,&v->str);
  }
  size_t st=*i;
  while((*i<s.size())&&(strchr(",}] \t\r\n",s[*i])==NULL)) {
    (*i)++;
  }
  std::string tok=s.substr(st,*i-st);
  if(tok=="null") {
    v->type=JVal::Null;
  }
  else if((tok=="true")||(tok=="false")) {
    v->type=JVal::Bool;
    v->str=tok;
  }
  else {
    v->type=JVal::Num;
    v->str=tok;
  }
  return !tok.empty();
}

static std::string Field(const JVal &o,const char *name)
{
  std::map<std::string,JVal>::const_iterator it=o.obj.find(name);
  if((it==o.obj.end())||(it->second.type!=JVal::Str)) {
    return "";
  }
  return Trim(it->second.str);
}

static std::string ReplaceAll(std::string s,const std::string &a,
			      const std::string &b)
{
  size_t p=0;
  while((p=s.find(a,p))!=std::string::npos) {
    s.replace(p,a.size(),b);
    p+=b.size();
  }
  return s;
}

//
// Turn one PAD document into the title to show listeners.  Returns false
// if the document should be ignored (keeps whatever is showing).
//
static bool PadToTitle(const std::string &doc,std::string *title)
{
  size_t i=0;
  JVal root;
  if(!JParse(doc,&i,&root)) {
    return false;
  }
  std::map<std::string,JVal>::const_iterator pu=root.obj.find("padUpdate");
  if((pu==root.obj.end())||(pu->second.type!=JVal::Obj)) {
    return false;
  }
  std::map<std::string,JVal>::const_iterator now=pu->second.obj.find("now");
  if((now==pu->second.obj.end())||(now->second.type!=JVal::Obj)) {
    *title=cfg.pad_fallback;     // nothing playing
    return true;
  }
  const JVal &n=now->second;
  std::string cart_type=Field(n,"cartType");
  if((!cart_type.empty())&&(cart_type!="audio")&&(cart_type!="Audio")) {
    return false;                // macro carts etc. don't change the title
  }
  std::string artist=Field(n,"artist");
  std::string name=Field(n,"title");
  if(name.empty()&&artist.empty()) {
    *title=cfg.pad_fallback;
    return true;
  }
  std::string t=cfg.pad_format;
  t=ReplaceAll(t,"%a",artist);
  t=ReplaceAll(t,"%t",name);
  t=ReplaceAll(t,"%b",Field(n,"album"));
  t=ReplaceAll(t,"%l",Field(n,"label"));
  t=Trim(t);
  // Tidy a dangling separator when artist or title was empty
  if((t.size()>=2)&&(t.compare(0,2,"- ")==0)) {
    t=Trim(t.substr(2));
  }
  if((t.size()>=2)&&(t.compare(t.size()-2,2," -")==0)) {
    t=Trim(t.substr(0,t.size()-2));
  }
  *title=t;
  return true;
}


//
// PAD client: connect to rdpadd and follow its JSON stream
//
static int PadConnect()
{
  struct addrinfo hints,*res=NULL;
  memset(&hints,0,sizeof(hints));
  hints.ai_family=AF_UNSPEC;
  hints.ai_socktype=SOCK_STREAM;
  char port[16];
  snprintf(port,sizeof(port),"%d",cfg.pad_port);
  if(getaddrinfo(cfg.pad_host.c_str(),port,&hints,&res)!=0) {
    return -1;
  }
  int fd=-1;
  for(struct addrinfo *a=res;a!=NULL;a=a->ai_next) {
    fd=socket(a->ai_family,a->ai_socktype,a->ai_protocol);
    if(fd<0) {
      continue;
    }
    if(connect(fd,a->ai_addr,a->ai_addrlen)==0) {
      break;
    }
    close(fd);
    fd=-1;
  }
  freeaddrinfo(res);
  return fd;
}


static void *PadThread(void *arg)
{
  bool logged=false;
  while(run_flag) {
    int fd=PadConnect();
    if(fd<0) {
      if(!logged) {
	syslog(LOG_WARNING,"unable to reach rdpadd at %s:%d (will keep trying)",
	       cfg.pad_host.c_str(),cfg.pad_port);
	logged=true;
      }
      st_pad_connected=false;
      for(int i=0;(i<50)&&run_flag;i++) {
	Sleep(100);
      }
      continue;
    }
    logged=false;
    st_pad_connected=true;
    syslog(LOG_INFO,"connected to rdpadd at %s:%d",cfg.pad_host.c_str(),
	   cfg.pad_port);

    //
    // Frame concatenated JSON documents by tracking brace depth
    //
    std::string doc;
    int depth=0;
    bool in_str=false,esc=false;
    while(run_flag) {
      struct pollfd pfd;
      pfd.fd=fd;
      pfd.events=POLLIN;
      int r=poll(&pfd,1,500);
      if(r<0) {
	if(errno==EINTR) {
	  continue;
	}
	break;
      }
      if(r==0) {
	continue;
      }
      char buf[4096];
      ssize_t n=recv(fd,buf,sizeof(buf),0);
      if(n<=0) {
	break;
      }
      for(ssize_t k=0;k<n;k++) {
	char c=buf[k];
	if(depth==0) {
	  if(c!='{') {
	    continue;
	  }
	  doc.clear();
	}
	doc+=c;
	if(in_str) {
	  if(esc) {
	    esc=false;
	  }
	  else if(c=='\\') {
	    esc=true;
	  }
	  else if(c=='"') {
	    in_str=false;
	  }
	  continue;
	}
	if(c=='"') {
	  in_str=true;
	}
	else if(c=='{') {
	  depth++;
	}
	else if(c=='}') {
	  if(--depth==0) {
	    std::string title;
	    if(PadToTitle(doc,&title)) {
	      SetTitle(title);
	    }
	  }
	}
	if(doc.size()>262144) {   // runaway; resynchronize
	  doc.clear();
	  depth=0;
	  in_str=esc=false;
	}
      }
    }
    close(fd);
    st_pad_connected=false;
    syslog(LOG_WARNING,"lost connection to rdpadd");
    for(int i=0;(i<20)&&run_flag;i++) {
      Sleep(100);
    }
  }
  return NULL;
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
    unsigned sent_serial=title_serial-1;   // force a send on (re)connect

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
      unsigned serial=title_serial;
      if(serial!=sent_serial) {
	std::string t=GetTitle();
	if(t.empty()||SendTitle(s,t)) {
	  sent_serial=serial;
	}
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
	  "\"dropped_frames\":%llu,\"xruns\":%u,\"jack_connected\":%s,"
	  "\"pad_connected\":%s,\"title\":\"%s\"}\n",
	  RDSTREAMD_VERSION,(long)time(NULL),names[st_state.load()],
	  JsonEscape(msg).c_str(),JsonEscape(cfg.host).c_str(),cfg.port,
	  JsonEscape(cfg.mount).c_str(),cfg.bitrate,(long)up,
	  (unsigned long long)st_bytes.load(),st_reconnects.load(),
	  (unsigned long long)st_dropped.load(),st_xruns.load(),
	  st_jack_ports?"true":"false",st_pad_connected?"true":"false",
	  JsonEscape(GetTitle()).c_str());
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
  pthread_t pad_th;
  bool pad_started=false;
  if(cfg.pad_port>0) {
    pthread_create(&pad_th,NULL,PadThread,NULL);
    pad_started=true;
  }

  //
  // Supervision loop: keep JACK ports wired and the status file fresh
  //
  int tick=0;
  while(run_flag) {
    if((tick%4)==0) {
      ConnectPorts();
    }
    if((cfg.pad_port<=0)&&!cfg.metadata_file.empty()&&((tick%2)==0)) {
      std::ifstream mf(cfg.metadata_file.c_str());
      std::string line;
      if(mf&&std::getline(mf,line)) {
	SetTitle(Trim(line));
      }
    }
    WriteStatus();
    Sleep(500);
    tick++;
  }
  pthread_join(th,NULL);
  if(pad_started) {
    pthread_join(pad_th,NULL);
  }
  WriteStatus();
  if(!jack_lost) {
    jack_client_close(jack_client);
  }
  syslog(LOG_INFO,"exiting%s",jack_lost?" (JACK server lost)":"");
  return jack_lost?1:0;
}
