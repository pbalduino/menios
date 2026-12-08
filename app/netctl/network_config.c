#include "network_config.h"
#include <string.h>
#include <stdbool.h>

static bool ipv4(const char* text, uint32_t* address) {
  uint32_t value=0;
  for(unsigned i=0;i<4;i++) {
    unsigned part=0, digits=0;
    while(*text>='0' && *text<='9') {
      if(++digits>3) { return false; }
      part=part*10+(*text++-'0');
    }
    if(!digits || part>255 || (i<3 ? *text++!='.' : *text!=0)) { return false; }
    value=(value<<8)|part;
  }
  *address=value; return true;
}
static bool unicast(uint32_t ip) { return ip && (ip>>24) && (ip>>24)!=127 && (ip>>28)<14; }
static char* trim(char* text) {
  while(*text==' ' || *text=='\t' || *text=='\r') { text++; }
  size_t n=strlen(text);
  while(n && (text[n-1]==' ' || text[n-1]=='\t' || text[n-1]=='\r')) { text[--n]=0; }
  return text;
}
static int fail(network_error_t* error, unsigned line, int index, const char* message) {
  *error=(network_error_t){line,index,message}; return -1;
}
int network_parse(const char* data, size_t size, net_policy_t* policy, network_error_t* error) {
  memset(policy,0,sizeof(*policy)); *error=(network_error_t){0,-1,NULL};
  if(size>NETWORK_FILE_MAX) { return fail(error,0,-1,"file exceeds 4096 bytes"); }
  unsigned seen[4]={0}, section_lines[4]={0}; int index=-1;
  unsigned line_number=0; bool version=false;
  for(size_t pos=0;pos<size;) {
    char line[NETWORK_LINE_MAX+1]; unsigned n=0; line_number++;
    while(pos<size && data[pos]!='\n') {
      unsigned char ch=data[pos++];
      if(n==NETWORK_LINE_MAX) { return fail(error,line_number,index,"line exceeds 256 bytes"); }
      if((ch<32 && ch!='\t' && ch!='\r') || ch>126) {
        return fail(error,line_number,index,"invalid character");
      }
      line[n++]=ch;
    }
    if(pos<size) { pos++; } line[n]=0;
    char* comment=strpbrk(line,"#;"); if(comment) { *comment=0; }
    char* text=trim(line); if(!*text) { continue; }
    if(*text=='[') {
      if(strlen(text)!=6 || strncmp(text,"[eth",4) || text[4]<'0' || text[4]>'3' || text[5]!=']') {
        return fail(error,line_number,index,"expected [eth0] through [eth3]");
      }
      if(!version) { return fail(error,line_number,-1,"version=1 must precede sections"); }
      index=text[4]-'0';
      if(section_lines[index]) { return fail(error,line_number,index,"duplicate section"); }
      section_lines[index]=line_number; policy->interfaces[index].metric=100+index; continue;
    }
    char* equal=strchr(text,'=');
    if(!equal) { return fail(error,line_number,index,"expected key=value"); }
    *equal=0; char* key=trim(text); char* value=trim(equal+1);
    if(index<0) {
      if(strcmp(key,"version") || strcmp(value,"1") || version) {
        return fail(error,line_number,index,"expected a single version=1");
      }
      version=true; policy->version=1; continue;
    }
    net_policy_interface_t* entry=&policy->interfaces[index]; unsigned bit;
    if(!strcmp(key,"method")) { bit=1; }
    else if(!strcmp(key,"address")) { bit=2; }
    else if(!strcmp(key,"netmask")) { bit=4; }
    else if(!strcmp(key,"gateway")) { bit=8; }
    else if(!strcmp(key,"dns")) { bit=16; }
    else if(!strcmp(key,"metric")) { bit=32; }
    else { return fail(error,line_number,index,"unknown key"); }
    if(seen[index]&bit) { return fail(error,line_number,index,"duplicate key"); }
    seen[index]|=bit;
    if(bit==1) {
      if(!strcmp(value,"dhcp")) { entry->method=NET_METHOD_DHCP; }
      else if(!strcmp(value,"static")) { entry->method=NET_METHOD_STATIC; }
      else if(!strcmp(value,"disabled")) { entry->method=NET_METHOD_DISABLED; }
      else { return fail(error,line_number,index,"method must be dhcp, static or disabled"); }
    } else if(bit==32) {
      unsigned metric=0;
      if(!*value) { return fail(error,line_number,index,"empty metric"); }
      for(char* p=value;*p;p++) {
        if(*p<'0' || *p>'9' || (metric=metric*10+(*p-'0'))>65535) {
          return fail(error,line_number,index,"metric must be 0..65535");
        }
      }
      entry->metric=metric;
    } else if(bit==16) {
      for(char* p=value;;) {
        char* end=strchr(p,','); if(end) { *end=0; }
        uint32_t ip;
        if(entry->dns_count==NET_DHCP_DNS_MAX || !ipv4(trim(p),&ip) || !unicast(ip)) {
          return fail(error,line_number,index,"dns requires 1..3 comma-separated IPv4 servers");
        }
        entry->dns[entry->dns_count++]=ip;
        if(!end) { break; } p=end+1;
      }
    } else {
      uint32_t* out=bit==2 ? &entry->address : bit==4 ? &entry->netmask : &entry->gateway;
      if(!ipv4(value,out)) { return fail(error,line_number,index,"invalid IPv4 value"); }
    }
  }
  if(!version) { return fail(error,1,-1,"missing version=1"); }
  for(unsigned i=0;i<4;i++) {
    if(!section_lines[i]) { continue; }
    net_policy_interface_t* entry=&policy->interfaces[i];
    if(!(seen[i]&1)) { return fail(error,section_lines[i],i,"missing method"); }
    if(entry->method==NET_METHOD_DISABLED) {
      if(seen[i]!=1) { return fail(error,section_lines[i],i,"disabled accepts only method"); }
      entry->metric=0;
    } else if(entry->method==NET_METHOD_DHCP) {
      if(seen[i]&14) { return fail(error,section_lines[i],i,"DHCP does not accept address/netmask/gateway"); }
    } else {
      uint32_t mask=entry->netmask, host=entry->address&~mask, gw=entry->gateway;
      if((seen[i]&6)!=6 || !unicast(entry->address) || !mask || ((~mask)&((~mask)+1)) ||
         (mask<0xfffffffeu && (!host || host==~mask))) {
        return fail(error,section_lines[i],i,"static requires a unicast address and contiguous netmask");
      }
      if((seen[i]&8) && (!unicast(gw) || (gw&mask)!=(entry->address&mask) || gw==entry->address ||
          (mask<0xfffffffeu && (!(gw&~mask) || (gw&~mask)==~mask)))) {
        return fail(error,section_lines[i],i,"gateway must be another host on the subnet");
      }
    }
  }
  return 0;
}
