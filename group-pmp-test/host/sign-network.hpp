#ifndef KEYSTONE_SIGN_NETWORK_HPP
#define KEYSTONE_SIGN_NETWORK_HPP
#include "../signing/protocol.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <vector>
#include <string>
#include <sstream>
#include <stdexcept>

// Workload names are Host inputs. The enclave checks the fixed-width key_name.
static inline const char* sign_workload_key(const char* workload) {
  if (std::strcmp(workload, "hmac") == 0) return "bench-hmac";
  if (std::strcmp(workload, "json") == 0) return "bench-json";
  return SIGN_KEY_NAME;
}

// HTTP parsing lives in the h11 gateway. This private, bounded IPC has explicit
// big-endian fields, independent of compiler padding or the CPU architecture.
struct SignNetwork {
  static const char* revision() { return "sign-http-v1-20261211"; }
  enum { HELLO=1, START=2, REQUEST=3, RESPONSE=4, ACK=5, FINISH=6, VERIFIED=7, ABORT=8, WATERMARK=9 };
  int listener=-1,fd=-1;
  std::string path;
  std::string workload="sign";
  bool negative_probe=false;
  bool model_placeholder=false;
  uint64_t begin=0,end=0,ingress=0,client_completed=0,uncertainty_ns=0,watermark=0;
  size_t input_bytes=0;
  bool enabled=false,verified=false;
  std::vector<std::vector<uint8_t>> inputs;
  std::vector<bool> present,responded;
  std::vector<uint64_t> client_received;
  std::vector<uint64_t> ingress_raw;
  std::vector<uint8_t> rx,tx;
  size_t tx_offset=0;
  ~SignNetwork() { if(fd>=0) close(fd); if(listener>=0) close(listener); if(!path.empty()) unlink(path.c_str()); }
  static void put(std::vector<uint8_t>& out,uint64_t x,unsigned bytes) {
    for(unsigned i=bytes;i;--i) out.push_back(static_cast<uint8_t>(x>>((i-1)*8)));
  }
  static uint64_t get(const uint8_t* p,unsigned bytes) {
    uint64_t x=0; for(unsigned i=0;i<bytes;++i) x=(x<<8)|p[i]; return x;
  }
  void open_endpoint(const char* socket_path,uint64_t requests,size_t bytes) {
    if(!socket_path || !*socket_path) return;
    if(requests>SIGN_MAX_REQUESTS || bytes>SIGN_INPUT_MAX) throw std::runtime_error("network limits");
    sockaddr_un addr={}; addr.sun_family=AF_UNIX;
    if(std::strlen(socket_path)>=sizeof(addr.sun_path)) throw std::runtime_error("IPC path too long");
    std::strcpy(addr.sun_path,socket_path);
    listener=socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if(listener<0 || bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) || listen(listener,1))
      throw std::runtime_error("network IPC bind (never remove an existing endpoint)");
    path=socket_path; chmod(path.c_str(),0600); enabled=true; input_bytes=bytes;
    inputs.resize(requests); present.resize(requests); responded.resize(requests); client_received.resize(requests);
    ingress_raw.resize(requests);
  }
  void send_frame(unsigned type,uint64_t id,const std::vector<uint8_t>& body) {
    if(body.size()>4096 || tx.size()-tx_offset>16*1024*1024) throw std::runtime_error("network IPC output bound");
    if(tx_offset==tx.size()) { tx.clear(); tx_offset=0; }
    put(tx,type,4); put(tx,body.size(),4); put(tx,id,8); tx.insert(tx.end(),body.begin(),body.end());
  }
  void hello(const std::string& prefix,unsigned workers,uint64_t interval,uint64_t burst,const char* mode,
             unsigned deadline,unsigned percentile,unsigned window) {
    static const char digits[]="0123456789abcdef";
    std::string id; for(unsigned char c:prefix) { id+=digits[c>>4]; id+=digits[c&15]; }
    std::ostringstream s;
    s<<"{\"revision\":\""<<revision()<<"\",\"round_id\":\""<<id<<"\",\"requests\":"<<inputs.size()
     <<",\"workers\":"<<workers<<",\"interval_us\":"<<interval<<",\"burst\":"<<burst
     <<",\"input_bytes\":"<<input_bytes<<",\"mode\":\""<<mode<<"\",\"deadline_ms\":"<<deadline
     <<",\"percentile\":"<<percentile<<",\"window_ms\":"<<window
     <<",\"workload\":\""<<workload<<"\",\"negative_probe\":"<<(negative_probe?"true":"false")
     <<",\"model_placeholder\":"<<(model_placeholder?"true":"false")<<"}";
    const std::string str=s.str(); send_frame(HELLO,0,std::vector<uint8_t>(str.begin(),str.end()));
  }
  void handle(unsigned type,uint64_t id,const uint8_t* data,size_t n,uint64_t now) {
    if(type==ABORT) throw std::runtime_error("HTTP client/gateway aborted the round");
    if(type==START) {
      if(begin || n!=16 || id) throw std::runtime_error("duplicate/invalid network start");
      begin=get(data,8); uncertainty_ns=get(data+8,8);
      if(begin<=now || begin-now>UINT64_C(10000000000) || uncertainty_ns>UINT64_C(10000000))
        throw std::runtime_error("network start/clock synchronization outside bounds");
    } else if(type==REQUEST) {
      if(!begin || !id || id>inputs.size() || n!=input_bytes+(workload=="hmac"?32:0) || present[id-1])
        throw std::runtime_error("duplicate/invalid HTTP request");
      inputs[id-1].assign(data,data+n); present[id-1]=true; ++ingress;
      ingress_raw[id-1]=now;
    } else if(type==ACK) {
      if(!id || id>inputs.size() || !responded[id-1] || n!=8 || client_received[id-1])
        throw std::runtime_error("duplicate/invalid client receipt");
      const uint64_t stamp=get(data,8);
      if(!begin || now<begin || !stamp || stamp>now-begin+uncertainty_ns+UINT64_C(10000000))
        throw std::runtime_error("client receipt clock invalid");
      client_received[id-1]=stamp; ++client_completed;
    } else if(type==WATERMARK) {
      if(!begin || now<begin || id || n!=8) throw std::runtime_error("invalid receipt watermark");
      const uint64_t stamp=get(data,8);
      if(stamp<watermark || stamp>now-begin+uncertainty_ns+UINT64_C(10000000))
        throw std::runtime_error("nonmonotonic receipt watermark");
      watermark=stamp;
    } else if(type==FINISH) {
      if(end || id || n!=8 || client_completed!=inputs.size()) throw std::runtime_error("incomplete network finish");
      const uint64_t elapsed=get(data,8);
      uint64_t last=0; for(uint64_t x:client_received) if(x>last) last=x;
      if(elapsed!=last) throw std::runtime_error("network finish must equal last client receipt");
      end=begin+elapsed;
    } else if(type==VERIFIED) {
      if(!end || n || id!=inputs.size() || verified) throw std::runtime_error("invalid client verification receipt");
      verified=true;
    } else throw std::runtime_error("unknown network frame");
  }
  void pump(uint64_t now) {
    if(!enabled) return;
    if(fd<0) {
      fd=accept4(listener,nullptr,nullptr,SOCK_NONBLOCK|SOCK_CLOEXEC);
      if(fd<0) { if(errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR) return; throw std::runtime_error("IPC accept"); }
    }
    unsigned operations=0;
    while(tx_offset<tx.size() && ++operations<64) {
      const ssize_t n=send(fd,tx.data()+tx_offset,tx.size()-tx_offset,MSG_NOSIGNAL);
      if(n>0) tx_offset+=static_cast<size_t>(n);
      else if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) break;
      else throw std::runtime_error("IPC send failed");
    }
    uint8_t buffer[8192]; operations=0;
    while(++operations<64) {
      const ssize_t n=recv(fd,buffer,sizeof(buffer),0);
      if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) break;
      if(n<=0) { if(verified) return; throw std::runtime_error("network peer disconnected"); }
      rx.insert(rx.end(),buffer,buffer+n);
      size_t at=0;
      while(rx.size()-at>=16) {
        const unsigned type=static_cast<unsigned>(get(rx.data()+at,4));
        const size_t size=static_cast<size_t>(get(rx.data()+at+4,4));
        const uint64_t id=get(rx.data()+at+8,8);
        if(size>4096) throw std::runtime_error("oversized network frame");
        if(rx.size()-at<16+size) break;
        handle(type,id,rx.data()+at+16,size,now); at+=16+size;
      }
      rx.erase(rx.begin(),rx.begin()+at);
    }
  }
  bool available(uint64_t id) const { return id && id<=present.size() && present[id-1]; }
  void request(sign_request& out,uint64_t id) const {
    if(!available(id)) throw std::runtime_error("missing network input");
    sign_make_request(&out,id,inputs[id-1].size());
    std::memset(out.key_name,0,sizeof(out.key_name));
    std::strcpy(out.key_name,sign_workload_key(workload.c_str()));
    if(!inputs[id-1].empty()) std::memcpy(out.input,inputs[id-1].data(),inputs[id-1].size());
  }
  void response(const sign_response& r) {
    if(!available(r.id) || responded[r.id-1]) throw std::runtime_error("unexpected network result");
    responded[r.id-1]=true;
    std::vector<uint8_t> payload; put(payload,r.worker,8);
    payload.insert(payload.end(),r.public_key,r.public_key+64);
    payload.insert(payload.end(),r.signature,r.signature+64); send_frame(RESPONSE,r.id,payload);
  }
};
#endif
