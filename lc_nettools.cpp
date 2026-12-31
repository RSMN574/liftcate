// lc_nettools.cpp : network diagnosis on the ESP32: arp, netstat, nmap, traceroute, dig, nc, iperf, wol
#include "lc_link.h"
#if LC_WITH_NETTOOLS
#include "lc_cmds.h"
#include "lc_job.h"
#include <WiFi.h>
#include <esp_netif.h>
#include <lwip/sockets.h>
#include <lwip/etharp.h>
#include <lwip/icmp.h>
#include <lwip/inet_chksum.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/udp.h>

static String ipStr(uint32_t a) { return IPAddress(a).toString(); }
static String macText(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof b, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
  return b;
}
static bool resolveHost(const String& h, IPAddress& ip) { return ip.fromString(h) || WiFi.hostByName(h.c_str(), ip) == 1; }
static void nonBlock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

// lwIP's own tables may only be touched from its task: these run there through esp_netif_tcpip_exec()
struct ArpList { int n = 0; uint32_t ip[ARP_TABLE_SIZE]; uint8_t mac[ARP_TABLE_SIZE][6]; };
static esp_err_t arpRead(void* p) {
  ArpList* l = (ArpList*)p;
  for (int i = 0; i < ARP_TABLE_SIZE; i++) {
    ip4_addr_t* ip; netif* nif; eth_addr* eth;
    if (!etharp_get_entry(i, &ip, &nif, &eth)) continue;
    l->ip[l->n] = ip->addr;
    memcpy(l->mac[l->n++], eth->addr, 6);
  }
  return ESP_OK;
}
int cmd_arp(ARGS) {
  (void)s; (void)in; (void)argc; (void)argv;
  ArpList l;
  esp_netif_tcpip_exec(arpRead, &l);
  for (int i = 0; i < l.n; i++) out.printf_P(PSTR("%-15s  %s\n"), ipStr(l.ip[i]).c_str(), macText(l.mac[i]).c_str());
  if (!l.n) out.println(F("arp: nothing yet (only hosts that this board talked to are listed; nmap -sn finds the others)"));
  return 0;
}

struct SockRow { bool udp; uint8_t state; uint16_t lport, rport; uint32_t lip, rip; };
struct SockList { int n = 0; SockRow r[48]; };
static esp_err_t sockRead(void* p) {
  SockList* l = (SockList*)p;
  auto add = [&](bool udp, int st, const ip_addr_t& a, uint16_t lp, const ip_addr_t& b, uint16_t rp) {
    if (l->n < 48) l->r[l->n++] = {udp, (uint8_t)st, lp, rp, IP_IS_V4(&a) ? ip_2_ip4(&a)->addr : 0, IP_IS_V4(&b) ? ip_2_ip4(&b)->addr : 0};
  };
  for (tcp_pcb_listen* t = tcp_listen_pcbs.listen_pcbs; t; t = t->next) { ip_addr_t none = {}; add(false, LISTEN, t->local_ip, t->local_port, none, 0); }
  for (tcp_pcb* t = tcp_active_pcbs; t; t = t->next) add(false, t->state, t->local_ip, t->local_port, t->remote_ip, t->remote_port);
  for (tcp_pcb* t = tcp_tw_pcbs; t; t = t->next) add(false, t->state, t->local_ip, t->local_port, t->remote_ip, t->remote_port);
  for (udp_pcb* u = udp_pcbs; u; u = u->next) add(true, 0, u->local_ip, u->local_port, u->remote_ip, u->remote_port);
  return ESP_OK;
}
int cmd_netstat(ARGS) {
  (void)s; (void)in; (void)argc; (void)argv;
  static const char* const ST[] = {"CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT"};
  std::unique_ptr<SockList> l(new SockList);
  esp_netif_tcpip_exec(sockRead, l.get());
  out.println(F("Proto Local Address          Foreign Address        State"));
  for (int i = 0; i < l->n; i++) {
    SockRow& r = l->r[i];
    String a = (r.lip ? ipStr(r.lip) : String('*')) + ':' + r.lport;
    String b = (r.rip ? ipStr(r.rip) : String('*')) + ':' + (r.rport ? String(r.rport) : String('*'));
    out.printf_P(PSTR("%-5s %-22s %-22s %s\n"), r.udp ? "udp" : "tcp", a.c_str(), b.c_str(), r.udp ? "" : r.state < 11 ? ST[r.state] : "?");
  }
  return 0;
}

// ---------------------------------------------------------------- nmap
static const char* svcName(int p) {
  static const struct { uint16_t p; const char* n; } S[] = {{21, "ftp"}, {22, "ssh"}, {23, "telnet"}, {25, "smtp"}, {53, "dns"}, {80, "http"},
    {81, "http-alt"}, {110, "pop3"}, {135, "msrpc"}, {139, "netbios"}, {143, "imap"}, {443, "https"}, {445, "smb"}, {502, "modbus"}, {554, "rtsp"},
    {631, "ipp"}, {993, "imaps"}, {1883, "mqtt"}, {3000, "http-alt"}, {3306, "mysql"}, {3389, "rdp"}, {5000, "http-alt"}, {5001, "iperf"},
    {5432, "postgresql"}, {5900, "vnc"}, {6379, "redis"}, {8080, "http-alt"}, {8123, "home-assistant"}, {8443, "https-alt"}, {8883, "mqtts"}, {9100, "printer"}};
  for (auto& e : S) if (e.p == p) return e.n;
  return "";
}
static const uint16_t COMMON_PORTS[] = {21, 22, 23, 25, 53, 80, 81, 110, 135, 139, 143, 443, 445, 502, 554, 631, 993, 1883, 3000, 3306, 3389,
  5000, 5001, 5432, 5900, 6379, 8080, 8123, 8443, 8883, 9100};

class PortScanTask : public StepCmd {
 public:
  static const int PAR = 5;         // connections at a time: sockets are few, services need some too
  String host;
  IPAddress ip;
  std::vector<uint16_t> ports;
  size_t next = 0;
  int open = 0, closed = 0, silent = 0;
  bool started = false;
  struct { int fd = -1; uint16_t port; uint32_t t0; } c[PAR];
  ~PortScanTask() { for (auto& x : c) if (x.fd >= 0) close(x.fd); }
  int step(Print& out, uint32_t& waitMs) override {
    if (!started) {
      if (!resolveHost(host, ip)) { out.println(String(F("nmap: unknown host ")) + host); return 2; }
      out.printf_P(PSTR("scanning %s (%s), %u ports\n"), host.c_str(), ip.toString().c_str(), (unsigned)ports.size());
      out.flush();
      started = true;
    }
    int busy = 0;
    for (auto& x : c) {
      if (x.fd < 0) {
        if (next >= ports.size()) continue;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) continue;       // out of sockets: try again in the next step
        nonBlock(fd);
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = (uint32_t)ip;
        a.sin_port = htons(ports[next]);
        x.port = ports[next++];
        x.t0 = millis();
        if (connect(fd, (sockaddr*)&a, sizeof a) == 0) { report(out, x.port); close(fd); continue; }
        if (errno != EINPROGRESS) { closed++; close(fd); continue; }
        x.fd = fd;
      }
      busy++;
      fd_set w;
      FD_ZERO(&w);
      FD_SET(x.fd, &w);
      timeval tv = {0, 0};
      if (select(x.fd + 1, nullptr, &w, nullptr, &tv) > 0) {
        int e = 0;
        socklen_t n = sizeof e;
        getsockopt(x.fd, SOL_SOCKET, SO_ERROR, &e, &n);
        if (!e) report(out, x.port); else closed++;
      } else if (millis() - x.t0 > 1000) silent++;
      else continue;
      close(x.fd);
      x.fd = -1;
      busy--;
    }
    if (!busy && next >= ports.size()) {
      out.printf_P(PSTR("%d open, %d closed, %d no answer\n"), open, closed, silent);
      return open ? 0 : 1;
    }
    waitMs = 5;
    return -1;
  }
  void report(Print& out, int p) { open++; out.printf_P(PSTR("%5d/tcp  open  %s\n"), p, svcName(p)); out.flush(); }
};

// nmap -sn: ask who has each address (ARP), so hosts that ignore ping show up too
struct ArpAsk { uint32_t ip; bool found; uint8_t mac[6]; };
static esp_err_t arpAskFn(void* p) {
  ip4_addr_t a = {((ArpAsk*)p)->ip};
  netif* n = ip4_route(&a);
  return n && (n->flags & NETIF_FLAG_ETHARP) && etharp_request(n, &a) == ERR_OK ? ESP_OK : ESP_FAIL;
}
static esp_err_t arpFindFn(void* p) {
  ArpAsk* q = (ArpAsk*)p;
  ip4_addr_t a = {q->ip};
  const ip4_addr_t* ip;
  eth_addr* eth;
  netif* n = ip4_route(&a);
  q->found = n && etharp_find_addr(n, &a, &eth, &ip) >= 0;
  if (q->found) memcpy(q->mac, eth->addr, 6);
  return ESP_OK;
}
class HostScanTask : public StepCmd {
 public:
  static const int PAR = 5;          // the ARP table is small
  uint32_t first = 0, last = 0, cur = 0, t0 = 0;   // host byte order
  int up = 0;
  uint8_t round = 0;
  bool wait = false;
  int step(Print& out, uint32_t& waitMs) override {
    if (!first) {
      bool ap = WiFi.status() != WL_CONNECTED;
      uint32_t me = ntohl((uint32_t)(ap ? WiFi.softAPIP() : WiFi.localIP())), mask = ntohl((uint32_t)(ap ? IPAddress(255, 255, 255, 0) : WiFi.subnetMask()));
      if (!me) { out.println(F("nmap: the network is down")); return 1; }
      if (~mask > 1023) mask = 0xFFFFFF00;   // a big network: only the /24 around this board
      first = cur = (me & mask) + 1;
      last = (me | ~mask) - 1;
      out.printf_P(PSTR("looking for hosts %s - %s\n"), ipStr(htonl(first)).c_str(), ipStr(htonl(last)).c_str());
      out.printf_P(PSTR("%-15s  this board\n"), ipStr(htonl(me)).c_str());
      out.flush();
      t0 = millis();
    }
    uint32_t end = min(cur + PAR - 1, last);
    if (!wait) {
      for (uint32_t h = cur; h <= end; h++) { ArpAsk q = {htonl(h), false, {}}; esp_netif_tcpip_exec(arpAskFn, &q); }
      wait = true;
      waitMs = 120;
      return -1;
    }
    wait = false;
    if (++round < 2) { waitMs = 0; return -1; }   // ask twice: WiFi drops broadcasts now and then
    round = 0;
    for (uint32_t h = cur; h <= end; h++) {
      ArpAsk q = {htonl(h), false, {}};
      esp_netif_tcpip_exec(arpFindFn, &q);
      if (q.found) { up++; out.printf_P(PSTR("%-15s  %s\n"), ipStr(q.ip).c_str(), macText(q.mac).c_str()); out.flush(); }
    }
    cur = end + 1;
    if (cur > last) { out.printf_P(PSTR("%d other hosts are up (%.1f s)\n"), up, (millis() - t0) / 1000.0); return 0; }
    waitMs = 0;
    return -1;
  }
};
static bool parsePorts(const String& s, std::vector<uint16_t>& v) {
  int st = 0;
  while (st < (int)s.length()) {
    int e = s.indexOf(',', st);
    if (e < 0) e = s.length();
    String p = s.substring(st, e);
    int d = p.indexOf('-');
    long a = (d < 0 ? p : p.substring(0, d)).toInt(), b = d < 0 ? a : p.substring(d + 1).toInt();
    if (a < 1 || b > 65535 || b < a) return false;
    for (long i = a; i <= b; i++) v.push_back(i);
    st = e + 1;
  }
  return !v.empty();
}

// ---------------------------------------------------------------- traceroute
class TraceTask : public StepCmd {
 public:
  String host;
  IPAddress ip;
  int fd = -1, ttl = 1, maxTtl = 30, tries = 0;
  uint16_t id = esp_random(), seq = 0;
  uint32_t t0 = 0;
  bool sent = false;
  ~TraceTask() { if (fd >= 0) close(fd); }
  int step(Print& out, uint32_t& waitMs) override {
    if (fd < 0) {
      if (!resolveHost(host, ip)) { out.println(String(F("traceroute: unknown host ")) + host); return 2; }
      fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
      if (fd < 0) { out.println(F("traceroute: no free socket")); return 1; }
      nonBlock(fd);
      out.printf_P(PSTR("traceroute to %s (%s), %d hops at most\n"), host.c_str(), ip.toString().c_str(), maxTtl);
    }
    if (!sent) {
      setsockopt(fd, IPPROTO_IP, IP_TTL, &ttl, sizeof ttl);
      uint8_t pkt[sizeof(icmp_echo_hdr) + 24];
      memset(pkt, 'l', sizeof pkt);
      icmp_echo_hdr* e = (icmp_echo_hdr*)pkt;
      ICMPH_TYPE_SET(e, ICMP_ECHO);
      ICMPH_CODE_SET(e, 0);
      e->chksum = 0;
      e->id = id;
      e->seqno = htons(++seq);
      e->chksum = inet_chksum(pkt, sizeof pkt);
      sockaddr_in to = {};
      to.sin_family = AF_INET;
      to.sin_addr.s_addr = (uint32_t)ip;
      t0 = micros();
      sendto(fd, pkt, sizeof pkt, 0, (sockaddr*)&to, sizeof to);
      sent = true;
    }
    uint8_t b[128];
    int n;
    while ((n = recv(fd, b, sizeof b, MSG_DONTWAIT)) > 0) {
      unsigned h = (b[0] & 15) * 4;
      if (n < (int)(h + 8)) continue;
      const icmp_echo_hdr* e = (const icmp_echo_hdr*)(b + h);
      int type = ICMPH_TYPE(e);
      bool mine = false;
      if (type == ICMP_ER) mine = e->id == id && e->seqno == htons(seq);
      else if (type == ICMP_TE || type == ICMP_DUR) {   // they carry our packet back: IP header + 8 bytes
        const uint8_t* q = b + h + 8;
        unsigned qh = (q[0] & 15) * 4;
        if (n >= (int)(h + 8 + qh + 8)) { const icmp_echo_hdr* o = (const icmp_echo_hdr*)(q + qh); mine = o->id == id && o->seqno == htons(seq); }
      }
      if (!mine) continue;
      uint32_t from;
      memcpy(&from, b + 12, 4);
      out.printf_P(PSTR("%2d  %-15s  %.1f ms\n"), ttl, ipStr(from).c_str(), (micros() - t0) / 1000.0);
      out.flush();
      return next(type == ICMP_ER ? 0 : type == ICMP_DUR ? 1 : -1, waitMs);
    }
    if (micros() - t0 < 1500000) { waitMs = 5; return -1; }
    sent = false;
    if (++tries < 2) return -1;
    out.printf_P(PSTR("%2d  *\n"), ttl);
    out.flush();
    return next(-1, waitMs);
  }
  int next(int rc, uint32_t& waitMs) {
    sent = false;
    tries = 0;
    waitMs = 0;
    return rc >= 0 ? rc : ++ttl > maxTtl ? 1 : -1;
  }
};

// ---------------------------------------------------------------- dig
static const struct { const char* n; uint16_t t; } DNS_TYPES[] = {{"A", 1}, {"NS", 2}, {"CNAME", 5}, {"SOA", 6}, {"PTR", 12}, {"MX", 15}, {"TXT", 16}, {"AAAA", 28}, {"SRV", 33}};
// a name out of a DNS packet (with compression pointers); -1 when the packet is broken, else the offset after it
static int dnsName(const uint8_t* b, int n, int o, String& name) {
  int after = -1, hops = 0;
  name = String();
  while (o < n) {
    int l = b[o++];
    if (!l) { if (!name.length()) name = "."; return after >= 0 ? after : o; }
    if ((l & 0xC0) == 0xC0) {
      if (o >= n || ++hops > 16) return -1;
      if (after < 0) after = o + 1;
      o = (l & 0x3F) << 8 | b[o];
      continue;
    }
    if (l > 63 || o + l > n) return -1;
    if (name.length()) name += '.';
    name.concat((const char*)b + o, l);
    o += l;
  }
  return -1;
}
class DigTask : public StepCmd {
 public:
  String name, server;
  uint16_t type = 1, id = esp_random();
  int fd = -1, tries = 0;
  uint32_t t0 = 0;
  ~DigTask() { if (fd >= 0) close(fd); }
  int step(Print& out, uint32_t& waitMs) override {
    if (fd < 0) {
      IPAddress ip = WiFi.dnsIP();
      if (server.length() && !resolveHost(server, ip)) { out.println(String(F("dig: unknown server ")) + server); return 2; }
      if (!(uint32_t)ip) { out.println(F("dig: no DNS server (network down?)")); return 2; }
      server = ip.toString();
      fd = socket(AF_INET, SOCK_DGRAM, 0);
      if (fd < 0) return 1;
      nonBlock(fd);
      sockaddr_in a = {};
      a.sin_family = AF_INET;
      a.sin_addr.s_addr = (uint32_t)ip;
      a.sin_port = htons(53);
      connect(fd, (sockaddr*)&a, sizeof a);
    }
    if (!t0) {
      std::vector<uint8_t> q = {(uint8_t)(id >> 8), (uint8_t)id, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0};
      int st = 0;
      while (st < (int)name.length()) {
        int e = name.indexOf('.', st);
        if (e < 0) e = name.length();
        if (e == st || e - st > 63) { out.println(F("dig: bad name")); return 2; }
        q.push_back(e - st);
        q.insert(q.end(), name.c_str() + st, name.c_str() + e);
        st = e + 1;
      }
      q.insert(q.end(), {0, (uint8_t)(type >> 8), (uint8_t)type, 0, 1});
      send(fd, q.data(), q.size(), 0);
      t0 = max<uint32_t>(millis(), 1);
    }
    uint8_t b[1024];
    int n = recv(fd, b, sizeof b, MSG_DONTWAIT);
    if (n >= 12 && (b[0] << 8 | b[1]) == id) return show(out, b, n);
    if (millis() - t0 > 2500) {
      t0 = 0;
      if (++tries >= 2) { out.println(String(F("dig: no answer from ")) + server); return 1; }
    }
    waitMs = 10;
    return -1;
  }
  int show(Print& out, const uint8_t* b, int n) {
    static const char* const RC[] = {"NOERROR", "FORMERR", "SERVFAIL", "NXDOMAIN", "NOTIMP", "REFUSED"};
    int rc = b[3] & 15, ans = b[6] << 8 | b[7], o = 12;
    out.printf_P(PSTR(";; %s, %d answers from %s in %lu ms%s\n"), rc < 6 ? RC[rc] : "error", ans, server.c_str(), millis() - t0, b[2] & 2 ? " (cut short)" : "");
    String s;
    for (int q = b[4] << 8 | b[5]; q > 0; q--) { o = dnsName(b, n, o, s); if (o < 0) return 1; o += 4; }
    for (int i = 0; i < ans; i++) {
      o = dnsName(b, n, o, s);
      if (o < 0 || o + 10 > n) return 1;
      int t = b[o] << 8 | b[o + 1], len = b[o + 8] << 8 | b[o + 9];
      uint32_t ttl = (uint32_t)b[o + 4] << 24 | b[o + 5] << 16 | b[o + 6] << 8 | b[o + 7];
      o += 10;
      if (o + len > n) return 1;
      const uint8_t* d = b + o;
      const char* tn = "?";
      for (auto& e : DNS_TYPES) if (e.t == t) tn = e.n;
      String v;
      if (t == 1 && len == 4) v = IPAddress(d[0], d[1], d[2], d[3]).toString();
      else if (t == 28 && len == 16) { char x[48]; inet_ntop(AF_INET6, d, x, sizeof x); v = x; }
      else if (t == 2 || t == 5 || t == 12 || t == 6) dnsName(b, n, o, v);
      else if (t == 15 && len > 2) { dnsName(b, n, o + 2, v); v = String(d[0] << 8 | d[1]) + ' ' + v; }
      else if (t == 33 && len > 6) { dnsName(b, n, o + 6, v); v += String(':') + (d[4] << 8 | d[5]); }
      else if (t == 16) for (int k = 0; k < len; k += d[k] + 1) { v += '"'; v.concat((const char*)d + k + 1, min<int>(d[k], len - k - 1)); v += F("\" "); }
      else v = String(len) + F(" bytes");
      out.printf_P(PSTR("%s  %u  %s  "), s.c_str(), (unsigned)ttl, tn);
      out.println(v);
      o += len;
    }
    return rc || !ans ? 1 : 0;
  }
};

// ---------------------------------------------------------------- nc
class NcTask : public StepCmd {
 public:
  String host, text;
  int port = 0;
  bool listen = false, udp = false;
  float sec = 0;
  WiFiServer* srv = nullptr;
  WiFiClient c;
  WiFiUDP u;
  bool up = false, had = false;
  uint32_t last = 0;
  ~NcTask() { c.stop(); if (udp) u.stop(); if (srv) { srv->end(); delete srv; } }
  int step(Print& out, uint32_t& waitMs) override {
    if (!up) {
      if (!last) last = max<uint32_t>(millis(), 1);
      if (listen && !udp) {
        if (!srv) { srv = new WiFiServer(port); srv->begin(port); }
        if (srv->hasClient()) { c = srv->accept(); up = true; }
        else if (sec > 0 && millis() - last > sec * 1000) return 1;
        else { waitMs = 20; return -1; }
      } else if (udp) {
        IPAddress ip;
        if (!u.begin(listen ? port : 0)) { out.println(F("nc: cannot open the port")); return 1; }
        if (!listen) {
          if (!resolveHost(host, ip)) { out.println(String(F("nc: unknown host ")) + host); return 2; }
          u.beginPacket(ip, port);
          u.write((const uint8_t*)text.c_str(), text.length());
          u.endPacket();
        }
        up = true;
      } else {
        if (!c.connect(host.c_str(), port, 5000)) { out.printf_P(PSTR("nc: cannot connect to %s:%d\n"), host.c_str(), port); return 1; }
        up = true;
      }
      if (!udp && text.length()) c.write((const uint8_t*)text.c_str(), text.length());
      last = millis();
    }
    uint8_t b[512];
    int n = 0;
    if (udp) { if (u.parsePacket() > 0) n = u.read(b, sizeof b); }
    else if (c.available()) n = c.read(b, sizeof b);
    if (n > 0) { out.write(b, n); out.flush(); last = millis(); had = true; waitMs = 0; return -1; }
    if (!udp && !c.connected()) return 0;
    if (sec > 0 && millis() - last > sec * 1000) return had ? 0 : 1;
    waitMs = 10;
    return -1;
  }
};

// ---------------------------------------------------------------- iperf (TCP, talks to iperf 2 on a computer)
class IperfTask : public StepCmd {
 public:
  String host;
  int port = 5001;
  float sec = 10;
  int fd = -1, lfd = -1;
  uint64_t total = 0, lastTotal = 0;
  uint32_t t0 = 0, lastAt = 0, idle = 0;
  uint8_t* buf = nullptr;
  static const int BUF = 5744;     // 4 full TCP segments
  ~IperfTask() { if (fd >= 0) close(fd); if (lfd >= 0) close(lfd); free(buf); }
  void line(Print& out, uint32_t a, uint32_t b, uint64_t bytes) {
    out.printf_P(PSTR("%5.1f - %4.1f s  %8.1f KB  %6.2f Mbit/s\n"), (a - t0) / 1000.0, (b - t0) / 1000.0, bytes / 1024.0, b > a ? bytes * 8.0 / 1000 / (b - a) : 0);
    out.flush();
  }
  int step(Print& out, uint32_t& waitMs) override {
    if (!buf && !(buf = (uint8_t*)calloc(BUF, 1))) return 1;
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (fd < 0 && host.length()) {
      IPAddress ip;
      if (!resolveHost(host, ip)) { out.println(String(F("iperf: unknown host ")) + host); return 2; }
      a.sin_addr.s_addr = (uint32_t)ip;
      fd = socket(AF_INET, SOCK_STREAM, 0);
      timeval tv = {5, 0};
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
      if (connect(fd, (sockaddr*)&a, sizeof a)) { out.printf_P(PSTR("iperf: cannot connect to %s:%d (run  iperf -s  there first)\n"), host.c_str(), port); return 1; }
    } else if (fd < 0) {
      if (lfd < 0) {
        lfd = socket(AF_INET, SOCK_STREAM, 0);
        int on = 1;
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
        if (bind(lfd, (sockaddr*)&a, sizeof a) || listen(lfd, 1)) { out.println(F("iperf: the port is in use")); return 1; }
        nonBlock(lfd);
        out.printf_P(PSTR("listening on port %d, run  iperf -c %s  on the other side\n"), port, WiFi.localIP().toString().c_str());
        out.flush();
      }
      fd = accept(lfd, nullptr, nullptr);
      if (fd < 0) { waitMs = 50; return -1; }
    }
    if (!t0) { nonBlock(fd); t0 = lastAt = millis(); }
    uint32_t s0 = millis();
    bool end = false;
    while (millis() - s0 < 10) {
      int n = host.length() ? ::send(fd, buf, BUF, 0) : recv(fd, buf, BUF, 0);
      if (n > 0) { total += n; idle = 0; continue; }
      int e = errno;
      if (n == 0) { end = true; break; }
      if (e != EAGAIN && e != EWOULDBLOCK && e != ENOMEM && e != ENOBUFS) {
        if (e != ECONNRESET) out.printf_P(PSTR("iperf: %s\n"), strerror(e));   // a client that is done may just hang up
        end = true;
        break;
      }
      if (!idle) idle = max<uint32_t>(millis(), 1);
      break;
    }
    uint32_t now = millis();
    if (host.length() && now - t0 >= sec * 1000) end = true;
    if (idle && now - idle > 10000) end = true;
    if (!end && now - lastAt >= 1000) { line(out, lastAt, now, total - lastTotal); lastAt = now; lastTotal = total; }
    if (end) { out.print(F("total ")); line(out, t0, now, total); return total ? 0 : 1; }
    waitMs = idle ? 1 : 0;
    return -1;
  }
};

// ---------------------------------------------------------------- the commands
static const char* usageOf(const String& c) {
  if (c == F("nmap")) return "usage: nmap host [-p 80,443,1-1000]  |  nmap -sn (which hosts are on this network)";
  if (c == F("traceroute")) return "usage: traceroute [-m hops] host";
  if (c == F("dig")) return "usage: dig name [A|AAAA|MX|TXT|NS|CNAME|SOA|SRV|PTR] [@server]";
  if (c == F("nc")) return "usage: nc [-u] [-w seconds] host port [text]  |  nc -l [-u] [-w seconds] port [text]   (text may come from a pipe)";
  return "usage: iperf -c host [-p port] [-t seconds]  |  iperf -s [-p port]      (iperf 2, TCP)";
}
static StepCmd* toolNew(int argc, String* argv, const String* in) {
  const String& c = argv[0];
  if (c == F("nmap")) {
    if (argc == 2 && argv[1] == F("-sn")) return new HostScanTask;
    PortScanTask* t = new PortScanTask;
    bool ok = true;
    for (int i = 1; i < argc; i++) {
      if (argv[i] == F("-p") && i + 1 < argc) ok = parsePorts(argv[++i], t->ports);
      else if (argv[i].startsWith("-")) ok = false;
      else t->host = argv[i];
      if (!ok) break;
    }
    if (!ok || !t->host.length()) { delete t; return nullptr; }
    if (t->ports.empty()) t->ports.assign(COMMON_PORTS, COMMON_PORTS + sizeof COMMON_PORTS / sizeof COMMON_PORTS[0]);
    return t;
  }
  if (c == F("traceroute")) {
    TraceTask* t = new TraceTask;
    for (int i = 1; i < argc; i++) {
      if (argv[i] == F("-m") && i + 1 < argc) { int m = argv[++i].toInt(); t->maxTtl = constrain(m, 1, 64); }
      else t->host = argv[i];
    }
    if (!t->host.length()) { delete t; return nullptr; }
    return t;
  }
  if (c == F("dig")) {
    DigTask* t = new DigTask;
    for (int i = 1; i < argc; i++) {
      String up = argv[i];
      up.toUpperCase();
      bool type = false;
      for (auto& e : DNS_TYPES) if (up == e.n) { t->type = e.t; type = true; }
      if (type) continue;
      if (argv[i][0] == '@') t->server = argv[i].substring(1);
      else t->name = argv[i];
    }
    IPAddress ip;
    if (ip.fromString(t->name)) {   // an address: look up its name
      t->name = String(ip[3]) + '.' + ip[2] + '.' + ip[1] + '.' + ip[0] + F(".in-addr.arpa");
      t->type = 12;
    }
    if (t->name.endsWith(".")) t->name.remove(t->name.length() - 1);
    if (!t->name.length()) { delete t; return nullptr; }
    return t;
  }
  if (c == F("nc")) {
    NcTask* t = new NcTask;
    std::vector<String> pos;
    for (int i = 1; i < argc; i++) {
      if (argv[i] == F("-l")) t->listen = true;
      else if (argv[i] == F("-u")) t->udp = true;
      else if (argv[i] == F("-w") && i + 1 < argc) t->sec = argv[++i].toFloat();
      else pos.push_back(argv[i]);
    }
    size_t need = t->listen ? 1 : 2;
    if (pos.size() < need) { delete t; return nullptr; }
    if (!t->listen) t->host = pos[0];
    t->port = pos[need - 1].toInt();
    for (size_t i = need; i < pos.size(); i++) { if (i > need) t->text += ' '; t->text += pos[i]; }
    if (t->text.length()) t->text += '\n';
    else if (in) t->text = *in;
    if (t->udp && !t->listen && t->sec <= 0) t->sec = 2;
    if (t->port < 1 || t->port > 65535) { delete t; return nullptr; }
    return t;
  }
  if (c == F("iperf")) {
    IperfTask* t = new IperfTask;
    bool srv = false;
    for (int i = 1; i < argc; i++) {
      if (argv[i] == F("-c") && i + 1 < argc) t->host = argv[++i];
      else if (argv[i] == F("-s")) srv = true;
      else if (argv[i] == F("-p") && i + 1 < argc) t->port = argv[++i].toInt();
      else if (argv[i] == F("-t") && i + 1 < argc) { float v = argv[++i].toFloat(); t->sec = constrain(v, 1, 3600); }
    }
    if (srv == (t->host.length() > 0)) { delete t; return nullptr; }
    return t;
  }
  return nullptr;
}
StepCmd* nettoolStepNew(int argc, String* argv) { return toolNew(argc, argv, nullptr); }
int cmd_nettool(ARGS) {
  (void)s;
  StepCmd* t = toolNew(argc, argv, in);
  if (!t) { out.println(usageOf(argv[0])); return 1; }
  return stepCmdRun(t, out);
}

// wol: the magic packet, 6 x FF and 16 x the address, to UDP port 9
int cmd_wol(ARGS) {
  (void)s; (void)in;
  unsigned v[6];
  if (argc < 2 || (sscanf(argv[1].c_str(), "%2x:%2x:%2x:%2x:%2x:%2x", v, v + 1, v + 2, v + 3, v + 4, v + 5) != 6 &&
                   sscanf(argv[1].c_str(), "%2x-%2x-%2x-%2x-%2x-%2x", v, v + 1, v + 2, v + 3, v + 4, v + 5) != 6)) {
    out.println(F("usage: wol aa:bb:cc:dd:ee:ff   (wake a computer on this network)"));
    return 1;
  }
  uint8_t p[102];
  memset(p, 0xFF, 6);
  for (int i = 6; i < 102; i++) p[i] = v[i % 6];
  WiFiUDP u;
  bool ok = u.begin(0) && u.beginPacket(IPAddress(255, 255, 255, 255), 9) && u.write(p, sizeof p) == sizeof p && u.endPacket();
  u.stop();
  out.println(ok ? F("magic packet sent") : F("wol: sending failed"));
  return ok ? 0 : 1;
}
#endif
