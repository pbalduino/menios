#include "dhcp_client.h"
#include <string.h>

#define DISCOVER 1
#define OFFER 2
#define REQUEST 3
#define ACK 5
#define NAK 6
#define RELEASE 7
#define COOKIE 0x63825363u
static uint32_t read32(const uint8_t* p) {
  return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3];
}
static void write32(uint8_t* p, uint32_t v) { p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v; }
static bool unicast(uint32_t ip) { return ip && (ip>>24) && (ip>>24)!=127 && (ip>>28)<14; }
static uint32_t random_next(dhcp_client_t* c) {
  uint32_t x=c->random; x^=x<<13; x^=x>>17; x^=x<<5; return c->random=x;
}
static void state(dhcp_client_t* c, unsigned value) {
  c->state=value; c->ops.state(c->context,value);
}
static void clear(dhcp_client_t* c) {
  c->ops.clear(c->context);
  unsigned index=c->lease.interface;
  c->lease=(net_dhcp_t){.interface=index}; c->offer=(net_dhcp_t){.interface=index};
  c->expires=c->renew_at=c->rebind_at=0;
}
static void begin(dhcp_client_t* c, uint64_t now) {
  c->xid=random_next(c); c->attempts=0; c->started=now; c->next=now;
  state(c,NET_DHCP_SELECTING);
}
static size_t option32(uint8_t* packet, size_t pos, unsigned code, uint32_t value) {
  packet[pos++]=code; packet[pos++]=4; write32(packet+pos,value); return pos+4;
}
static void transmit(dhcp_client_t* c, unsigned type, uint64_t now) {
  uint8_t packet[DHCP_PACKET_MAX]={0};
  packet[0]=1; packet[1]=1; packet[2]=6; write32(packet+4,c->xid);
  uint64_t seconds=(now-c->started)/1000; if(seconds>65535) { seconds=65535; }
  packet[8]=seconds>>8; packet[9]=seconds;
  bool active=c->lease.address!=0;
  uint32_t destination=UINT32_MAX;
  if(active) {
    write32(packet+12,c->lease.address);
    if(type==RELEASE || c->state==NET_DHCP_RENEWING) { destination=c->lease.server; }
  } else { packet[10]=0x80; } // Ask servers to broadcast until the address is installed.
  memcpy(packet+28,c->mac,6); write32(packet+236,COOKIE);
  size_t n=240;
  packet[n++]=53; packet[n++]=1; packet[n++]=type;
  packet[n++]=61; packet[n++]=7; packet[n++]=1; memcpy(packet+n,c->mac,6); n+=6;
  if(type==REQUEST && !active) {
    n=option32(packet,n,50,c->offer.address); n=option32(packet,n,54,c->offer.server);
  } else if(type==RELEASE) { n=option32(packet,n,54,c->lease.server); }
  if(type!=RELEASE) {
    packet[n++]=57; packet[n++]=2; packet[n++]=DHCP_PACKET_MAX>>8; packet[n++]=DHCP_PACKET_MAX&255;
    const uint8_t parameters[]={55,6,1,3,6,51,58,59};
    memcpy(packet+n,parameters,sizeof(parameters)); n+=sizeof(parameters);
  }
  packet[n++]=255;
  c->ops.send(c->context,destination,packet,n<300 ? 300 : n);
}

typedef struct {
  net_dhcp_t lease;
  unsigned type, overload, seen;
} reply_t;
// Unknown options are skipped; singleton duplicates and malformed known options
// are rejected. Overloaded file/sname fields are parsed with their own bounds.
static bool options(reply_t* r, const uint8_t* p, size_t length, bool main) {
  for(size_t i=0;i<length;) {
    unsigned code=p[i++];
    if(code==255) { return true; }
    if(!code) { continue; }
    if(i==length) { return false; }
    unsigned n=p[i++];
    if(n>length-i) { return false; }
    unsigned bit=0;
    switch(code) {
      case 1: bit=1; break;
      case 3: bit=2; break;
      case 6: bit=4; break;
      case 51: bit=8; break;
      case 53: bit=16; break;
      case 54: bit=32; break;
      case 58: bit=64; break;
      case 59: bit=128; break;
      case 52: bit=256; break;
      default: break;
    }
    if(bit && (r->seen&bit)) { return false; }
    r->seen|=bit;
    if(code==53) {
      if(n!=1) { return false; } r->type=p[i];
    } else if(code==52) {
      if(!main || n!=1 || !p[i] || p[i]>3) { return false; } r->overload=p[i];
    } else if(code==3 || code==6) {
      if(!n || n%4) { return false; }
      for(unsigned j=0;j<n;j+=4) { if(!unicast(read32(p+i+j))) { return false; } }
      if(code==3) { r->lease.gateway=read32(p+i); }
      else {
        r->lease.dns_count=n/4<NET_DHCP_DNS_MAX ? n/4 : NET_DHCP_DNS_MAX;
        for(unsigned j=0;j<r->lease.dns_count;j++) { r->lease.dns[j]=read32(p+i+j*4); }
      }
    } else if(bit && code!=52) {
      if(n!=4) { return false; }
      uint32_t value=read32(p+i);
      switch(code) {
        case 1: r->lease.netmask=value; break;
        case 51: r->lease.lease_seconds=value; break;
        case 54: r->lease.server=value; break;
        case 58: r->lease.renewal_seconds=value; break;
        case 59: r->lease.rebinding_seconds=value; break;
      }
    }
    i+=n;
  }
  return false; // END is mandatory, including in overloaded option fields.
}
static bool parse(dhcp_client_t* c, const uint8_t* p, size_t length, reply_t* r) {
  if(length<241 || length>DHCP_PACKET_MAX || p[0]!=2 || p[1]!=1 || p[2]!=6 ||
     read32(p+4)!=c->xid || memcmp(p+28,c->mac,6) || read32(p+236)!=COOKIE) { return false; }
  if(!options(r,p+240,length-240,true) ||
     ((r->overload&1) && !options(r,p+108,128,false)) ||
     ((r->overload&2) && !options(r,p+44,64,false)) ||
     !(r->seen&16) || !(r->seen&32) || !unicast(r->lease.server)) { return false; }
  if(r->type==NAK) { return true; }
  if(r->type!=OFFER && r->type!=ACK) { return false; }
  r->lease.address=read32(p+16);
  if(!r->lease.address && c->lease.address && r->type==ACK) { r->lease.address=c->lease.address; }
  // A complete mask and lease are required; never silently reuse stale DNS/routes.
  uint32_t mask=r->lease.netmask, host=r->lease.address&~mask;
  if(!(r->seen&1) || !(r->seen&8) || !unicast(r->lease.address) || !mask ||
     ((~mask)&((~mask)+1)) || (mask<0xfffffffeu && (!host || host==~mask)) ||
     (r->lease.gateway && ((r->lease.gateway&mask)!=(r->lease.address&mask) ||
      r->lease.gateway==r->lease.address || (mask<0xfffffffeu &&
      (!(r->lease.gateway&~mask) || (r->lease.gateway&~mask)==~mask)))) ||
     r->lease.lease_seconds<4) { return false; }
  uint32_t seconds=r->lease.lease_seconds;
  if(!(r->seen&64)) { r->lease.renewal_seconds=seconds/2; }
  if(!(r->seen&128)) { r->lease.rebinding_seconds=(uint64_t)seconds*7/8; }
  return r->lease.renewal_seconds && r->lease.renewal_seconds<r->lease.rebinding_seconds &&
    r->lease.rebinding_seconds<seconds;
}
void dhcp_init(dhcp_client_t* c, unsigned interface, const uint8_t mac[6], uint32_t seed,
               const dhcp_ops_t* ops, void* context) {
  memset(c,0,sizeof(*c)); c->ops=*ops; c->context=context; c->random=seed ? seed : 1;
  c->lease.interface=interface; memcpy(c->mac,mac,6); state(c,NET_DHCP_WAITING);
}
void dhcp_tick(dhcp_client_t* c, uint64_t now, bool link_up, uint64_t link_changes) {
  if(!c->link_seen || c->link_changes!=link_changes || c->link_up!=link_up) {
    clear(c); c->link_seen=true; c->link_changes=link_changes; c->link_up=link_up;
    c->next=now;
    if(link_up) { begin(c,now); } else { state(c,NET_DHCP_WAITING); }
  }
  if(!link_up) { return; }
  if(c->expires && now>=c->expires) { clear(c); begin(c,now); }
  if(c->state==NET_DHCP_WAITING && now>=c->next) { begin(c,now); }
  if(c->state==NET_DHCP_BOUND && now>=c->renew_at) {
    c->xid=random_next(c); c->started=now; c->next=now; state(c,NET_DHCP_RENEWING);
  }
  if(c->state==NET_DHCP_RENEWING && now>=c->rebind_at) {
    c->next=now; state(c,NET_DHCP_REBINDING);
  }
  if(c->state==NET_DHCP_BOUND || c->state==NET_DHCP_WAITING || now<c->next) { return; }
  if(c->state==NET_DHCP_SELECTING || c->state==NET_DHCP_REQUESTING) {
    if(c->attempts==4) { state(c,NET_DHCP_WAITING); c->next=now+60000; return; }
    transmit(c,c->state==NET_DHCP_SELECTING ? DISCOVER : REQUEST,now);
    c->next=now+(4000ull<<c->attempts++)+(random_next(c)%1000);
  } else {
    transmit(c,REQUEST,now);
    uint64_t boundary=c->state==NET_DHCP_RENEWING ? c->rebind_at : c->expires;
    uint64_t delay=(boundary-now)/2;
    if(delay<1000) { delay=1000; } if(delay>60000) { delay=60000; }
    c->next=now+delay;
  }
}
void dhcp_input(dhcp_client_t* c, const uint8_t* packet, size_t length, uint64_t now) {
  reply_t reply={0};
  if(!c->link_up || !parse(c,packet,length,&reply)) { return; }
  net_dhcp_t* lease=&reply.lease;
  if(c->state==NET_DHCP_SELECTING && reply.type==OFFER) {
    c->offer=*lease; c->attempts=0; c->next=now; state(c,NET_DHCP_REQUESTING); return;
  }
  bool initial=c->state==NET_DHCP_REQUESTING;
  bool renew=c->state==NET_DHCP_RENEWING, rebind=c->state==NET_DHCP_REBINDING;
  if(!initial && !renew && !rebind) { return; }
  if((initial && lease->server!=c->offer.server) || (renew && lease->server!=c->lease.server)) { return; }
  if(reply.type==NAK) {
    clear(c); state(c,NET_DHCP_WAITING); c->next=now+10000+(random_next(c)%1000); return;
  }
  if(reply.type!=ACK || lease->address!=(initial ? c->offer.address : c->lease.address) ||
     (!initial && now>=c->expires)) { return; }
  lease->interface=c->lease.interface; lease->link_changes=c->link_changes;
  if(c->ops.apply(c->context,lease)) {
    clear(c); state(c,NET_DHCP_WAITING); c->next=now+10000; return;
  }
  c->lease=*lease;
  c->renew_at=now+(uint64_t)lease->renewal_seconds*1000;
  c->rebind_at=now+(uint64_t)lease->rebinding_seconds*1000;
  c->expires=now+(uint64_t)lease->lease_seconds*1000;
  if(lease->lease_seconds==UINT32_MAX) { c->renew_at=c->rebind_at=c->expires=UINT64_MAX; }
  state(c,NET_DHCP_BOUND);
}
void dhcp_stop(dhcp_client_t* c, uint64_t now) {
  if(c->lease.address && now<c->expires && c->link_up) { transmit(c,RELEASE,now); }
  clear(c); state(c,NET_DHCP_OFF);
}
