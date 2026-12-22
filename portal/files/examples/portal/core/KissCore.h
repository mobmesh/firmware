#pragma once
/*
 * MobMesh portal: portable core (no Arduino, no MeshCore headers).
 * Taken from Ratatosk Modem 0.6.1 (examples/ratatosk_ble_modem/core/KissCore.h).
 *
 * Everything here builds with a plain host C++ compiler so it can be unit
 * tested on a PC (see ../test/). The firmware glue (USB Stream, Nordic UART
 * Service on nRF52 / ESP32) implements HostPort and hands it to HostMux.
 *
 * KISS framing is byte-for-byte the same as examples/kiss_modem: FEND 0xC0,
 * FESC 0xDB, TFEND 0xDC, TFESC 0xDD, max 512 decoded bytes per frame.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace rbm {

static const uint8_t FEND  = 0xC0;
static const uint8_t FESC  = 0xDB;
static const uint8_t TFEND = 0xDC;
static const uint8_t TFESC = 0xDD;

static const uint16_t MAX_FRAME   = 512;                 // decoded bytes incl. type byte
static const uint16_t MAX_ENCODED = 2 + 2 * (MAX_FRAME + 2);

// Portal KISS service: the mux link. Its own UUIDs so it shares a connection with companion clients on NUS.
#define RBM_KISS_SERVICE_UUID "E8700001-2EA8-4ACD-B7EB-B50DC56FF1FA"
#define RBM_KISS_RX_UUID      "E8700002-2EA8-4ACD-B7EB-B50DC56FF1FA"  // host -> radio (write)
#define RBM_KISS_TX_UUID      "E8700003-2EA8-4ACD-B7EB-B50DC56FF1FA"  // radio -> host (notify)
// Nordic UART Service: MeshCore companion commands (same UUIDs as MeshCore companion BLE)
#define RBM_NUS_SERVICE_UUID "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define RBM_NUS_RX_UUID      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"  // host -> radio (write)
#define RBM_NUS_TX_UUID      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"  // radio -> host (notify)

// No vendor BLE commands: the PIN is a build parameter (BLE_PIN_CODE) and the
// host learns the link state from its own BLE stack.

/* ---------------------------------------------------------------- decoder */

// Byte-wise KISS decoder with the exact semantics of the stock kiss_modem:
//  - bytes before the first FEND are ignored
//  - FEND ends a frame (if non-empty) and starts the next one
//  - FESC + TFEND/TFESC unescape; FESC + anything else drops that byte
//  - more than MAX_FRAME bytes without FEND: frame discarded, decoder waits
//    for the next FEND
class KissDecoder {
  uint8_t  _buf[MAX_FRAME];
  uint16_t _len;
  uint16_t _done_len;
  bool     _escaped;
  bool     _active;
public:
  KissDecoder() { reset(); }
  void reset() { _len = 0; _done_len = 0; _escaped = false; _active = false; }
  // Returns true when b completed a frame; frame()/length() are then valid
  // until the next call to feed().
  bool feed(uint8_t b);
  const uint8_t* frame() const { return _buf; }
  uint16_t length() const { return _done_len; }
};

/* ---------------------------------------------------------------- encoder */

// Encodes FEND type data FEND with escaping. Returns encoded length, 0 if it
// does not fit in max_len.
uint16_t kissEncode(uint8_t type, const uint8_t* data, uint16_t len, uint8_t* dest, uint16_t max_len);
// Same for a SetHardware frame: FEND 0x06 sub data FEND.
uint16_t kissEncodeHw(uint8_t sub, const uint8_t* data, uint16_t len, uint8_t* dest, uint16_t max_len);
// Length kissEncode would produce, without writing.
uint16_t kissEncodedLen(uint8_t type, const uint8_t* data, uint16_t len);

/* ------------------------------------------------------------- byte ring */

// Fixed ring buffer. push() is all-or-nothing so a frame is never split.
// Single-producer / single-consumer safe on one core when the producer only
// calls push*() and the consumer only peek/consume (indices are volatile and
// each side writes only its own index).
template <uint16_t N>
class ByteRing {
  uint8_t _buf[N];
  volatile uint16_t _head;  // next read
  volatile uint16_t _tail;  // next write
public:
  ByteRing() : _head(0), _tail(0) {}
  uint16_t capacity() const { return N - 1; }
  uint16_t used() const { uint16_t h = _head, t = _tail; return (uint16_t)((t + N - h) % N); }
  uint16_t freeSpace() const { return (uint16_t)(capacity() - used()); }
  bool empty() const { return _head == _tail; }
  void clear() { _head = _tail; }
  bool push(const uint8_t* d, uint16_t len) {
    if (len > freeSpace()) return false;
    uint16_t t = _tail;
    for (uint16_t i = 0; i < len; i++) { _buf[t] = d[i]; t = (uint16_t)((t + 1) % N); }
    _tail = t;
    return true;
  }
  // Accepts as many bytes as fit (used for raw RX from a link). Returns count.
  uint16_t pushSome(const uint8_t* d, uint16_t len) {
    uint16_t n = freeSpace();
    if (len < n) n = len;
    push(d, n);
    return n;
  }
  // Pointer to the longest contiguous readable run.
  const uint8_t* peek(uint16_t* n) const {
    uint16_t h = _head, t = _tail;
    *n = (t >= h) ? (uint16_t)(t - h) : (uint16_t)(N - h);
    return &_buf[h];
  }
  void consume(uint16_t n) { _head = (uint16_t)((_head + n) % N); }
  int popByte() {
    if (empty()) return -1;
    uint8_t b = _buf[_head];
    consume(1);
    return b;
  }
};

/* ------------------------------------------------------------- host port */

// One physical host connection (USB CDC, BLE NUS). All calls are non-blocking.
class HostPort {
public:
  virtual ~HostPort() {}
  // Copies up to max received bytes into buf, returns count (0 if none).
  virtual int readSome(uint8_t* buf, int max) = 0;
  // Offers len bytes, returns how many were accepted now (0 = try later).
  virtual int writeSome(const uint8_t* buf, int len) = 0;
  // True when a host is attached and can receive (BLE: connected, paired,
  // notifications enabled; USB: port opened).
  virtual bool isReady() = 0;
  // True while a host is attached at all (BLE connected and subscribed; USB:
  // port opened by the host). Used only to decide whether received packets
  // are kept in the RxStore. Default: same as isReady().
  virtual bool hostPresent() { return isReady(); }
};

/* -------------------------------------------------------------- host mux */

#ifndef RBM_LINK_OUT_SIZE
#define RBM_LINK_OUT_SIZE 2048
#endif
#ifndef RBM_MAX_LINKS
#define RBM_MAX_LINKS 2
#endif
#ifndef RBM_STALL_MS
#define RBM_STALL_MS 2000
#endif
#ifndef RBM_READ_BUDGET
#define RBM_READ_BUDGET 512   // bytes read per link per poll, keeps the loop fair
#endif

struct LinkStats {
  uint32_t frames_in;
  uint32_t frames_out;
  uint32_t rx_skipped;     // radio frames not delivered because the link was full / not ready
  uint32_t stalls;         // output cleared because the host stopped reading
};

// Holds every host link. Routing rules:
//  - each link has its own KISS decoder, so USB and BLE bytes never mix
//  - replies go to the link that sent the last complete frame (sendTo)
//  - received radio frames go to every ready link (broadcastRx), as a whole
//    DATA frame (+ RX_META) or not at all for that link; never a partial frame
//  - a ready link that accepts nothing for RBM_STALL_MS has its output
//    cleared and is ignored for back-pressure until it accepts bytes again
//  - a link that stays nearly full for RBM_STALL_MS while still taking a
//    trickle is slow: it is ignored for back-pressure until it drains to half,
//    so one slow host never holds the others' replies
class HostMux {
  struct Link {
    HostPort* port;
    KissDecoder dec;
    ByteRing<RBM_LINK_OUT_SIZE> out;
    uint32_t last_progress_ms;
    bool stalled;
    bool slow;               // nearly full for RBM_STALL_MS while still draining a little
    uint32_t full_since_ms;  // when out last went nearly full; 0 = not full
    bool busy_error_pending;
    bool was_ready;
    bool rx_seq;   // SetRxSeq: received packets carry their buffer seq (RX_SEQ after RX_META)
    LinkStats stats;
  };
  Link _links[RBM_MAX_LINKS];
  int _count;
  uint8_t _scratch[MAX_ENCODED];
  int _poll_next;   // round-robin start for pollFrame

  bool pushEncoded(int li, uint16_t len);
public:
  HostMux() : _count(0), _poll_next(0) {}
  // Returns link index or -1 when full.
  int addLink(HostPort* port);
  int count() const { return _count; }
  bool isReady(int li) { return li >= 0 && li < _count && _links[li].port->isReady(); }
  bool hostPresent(int li) { return li >= 0 && li < _count && _links[li].port->hostPresent(); }
  uint16_t outFree(int li) const { return _links[li].out.freeSpace(); }

  // Reads input from all links. Returns the index of a link that completed a
  // frame (frame()/frameLen() valid until the next pollFrame), or -1 when no
  // complete frame is waiting. Call repeatedly until -1.
  int pollFrame();
  const uint8_t* frame(int li) const { return _links[li].dec.frame(); }
  uint16_t frameLen(int li) const { return _links[li].dec.length(); }

  // Queues one whole KISS frame to one link. False if link invalid, not
  // ready or out of room (nothing queued then).
  bool sendTo(int li, uint8_t type, const uint8_t* data, uint16_t len);
  bool sendHwTo(int li, uint8_t sub, const uint8_t* data, uint16_t len);

  // Radio frame to every ready link: DATA frame and, if meta != nullptr, the
  // SetHardware RX_META frame (sub 0xF9, 2 bytes) right after it. A link gets
  // both or nothing. Returns number of links that got it. `type` is the KISS
  // type byte of the DATA frame: 0x00 = port 0 (network A), 0x10 = port 1 (B).
  // A link that turned on SetRxSeq also gets RX_SEQ (sub 0xFA, seq u32) after them when seq is not 0.
  int broadcastRx(const uint8_t* pkt, uint16_t len, const uint8_t* meta2, uint8_t type = 0x00, uint32_t seq = 0);

  // SetRxSeq for one link; cleared when the link goes away.
  void setRxSeq(int li, bool on) { if (li >= 0 && li < _count) _links[li].rx_seq = on; }
  bool rxSeq(int li) const { return li >= 0 && li < _count && _links[li].rx_seq; }

  // Pushes queued output to the ports, one write per link per call; detects stalls.
  void flush(uint32_t now_ms);
  // Drops queued output for links that are no longer ready (disconnects).
  // Done inside flush() as well.

  // True when a ready, non-stalled link cannot take a worst-case radio frame
  // pair. The main loop then pauses reading the radio, like the stock modem.
  bool backedUp() const;
  bool anyOutputPending() const;

  void setBusyErrorPending(int li) { if (li >= 0 && li < _count) _links[li].busy_error_pending = true; }
  bool busyErrorPending(int li) const { return li >= 0 && li < _count && _links[li].busy_error_pending; }
  void clearBusyErrorPending(int li) { if (li >= 0 && li < _count) _links[li].busy_error_pending = false; }

  uint16_t outUsed(int li) const { return _links[li].out.used(); }
  const LinkStats& stats(int li) const { return _links[li].stats; }
  bool stalled(int li) const { return _links[li].stalled; }
  bool slow(int li) const { return _links[li].slow; }

  // Worst-case bytes for a 255-byte radio packet + RX_META + RX_SEQ, fully escaped.
  static uint16_t worstRxPair() { return (uint16_t)(2 + 2 * (1 + 255) + 2 + 2 * (2 + 2) + 2 + 2 * (2 + 4)); }
};

/* ------------------------------------------------------------ rx store */

// Received radio packets kept while no host is attached, oldest first. Plain
// storage: a byte ring of records [len u8, port u8, snr i8, rssi i8,
// rx_ms u32 LE, packet]. When a new packet does not fit, the oldest records
// are dropped (and counted) until it does. The buffer memory is given by the
// caller so it can be a static array sized per board (RBM_RX_STORE_SIZE).
#ifndef RBM_RX_STORE_SIZE
  #if defined(ESP32)
    #define RBM_RX_STORE_SIZE 98304
  #else
    #define RBM_RX_STORE_SIZE 65536
  #endif
#endif

static const uint8_t  RX_STORE_HDR = 8;           // record header in the ring
static const uint8_t  RX_STORE_OUT_HDR = 7;       // [port, age_s u32, snr, rssi]
static const uint16_t RX_STORE_OUT_MAX = RX_STORE_OUT_HDR + 255;
static const uint8_t  RX_STORE_END_LEN = 8;       // [delivered u32, dropped u32]

class RxStore {
  uint8_t* _buf;
  uint32_t _size;
  uint32_t _head;     // oldest record
  uint32_t _used;     // bytes in use
  uint32_t _count;    // records in use
  uint32_t _dropped;  // records dropped because the store was full
  uint8_t at(uint32_t off) const { return _buf[(_head + off) % _size]; }
  void dropOldest();
public:
  RxStore(uint8_t* buf, uint32_t size) : _buf(buf), _size(size) { clear(); }
  void clear() { _head = 0; _used = 0; _count = 0; _dropped = 0; }
  bool empty() const { return _count == 0; }
  uint32_t count() const { return _count; }
  uint32_t dropped() const { return _dropped; }
  uint32_t bytesUsed() const { return _used; }
  uint32_t capacity() const { return _size; }
  void resetDropped() { _dropped = 0; }
  // Keeps one packet (1..255 bytes). False only for a bad length.
  bool push(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len, uint32_t now_ms);
  // Removes the oldest record and writes it as [port, age_s u32 LE, snr, rssi,
  // packet] to out (at least RX_STORE_OUT_MAX bytes). age_s = whole seconds
  // from reception to now_ms. Returns the length written, 0 when empty.
  uint16_t pop(uint32_t now_ms, uint8_t* out);
  // [delivered u32 LE, dropped u32 LE] into out (RX_STORE_END_LEN bytes).
  static void endPayload(uint32_t delivered, uint32_t dropped, uint8_t* out);
};

/* ----------------------------------------------------------- BLE helpers */

// ATT payload per notification for a negotiated MTU (MTU - 3 header bytes,
// never below the 20 bytes of the default 23-byte MTU), capped by avail.
uint16_t notifyChunk(uint16_t mtu, uint16_t avail);

// "MobMesh XXXX 📡" from the last two bytes of a chip id (the 6-byte BLE MAC
// address in display order, most significant byte first). id_len >= 2.
// out must hold at least 18 bytes. Returns length (17), 0 on bad arguments.
int bleName(const uint8_t* chip_id, int id_len, char* out, int out_size);

// The portal class mark in the BLE advertisement: manufacturer data with the
// test company id 0xFFFF (little-endian FF FF), then 'T', a class byte (high
// nibble = format version 1, low nibble = board kind) and the board's highest
// LoRa TX power in dBm (signed). The app finds portals by it. out must hold
// 5 bytes. Returns 5, or 0 on bad arguments. With power_mode 0 (battery) or 1
// (mains) the last byte is 0x80 | mains << 6 | dBm (0-63); -1 leaves it out.
enum : uint8_t { PORTAL_BOARD_OTHER = 0, PORTAL_BOARD_HELTEC_V4 = 1, PORTAL_BOARD_T096 = 2, PORTAL_BOARD_V4_R8 = 3, PORTAL_BOARD_TRACKER_V2 = 4,
                 PORTAL_BOARD_T1000E = 5, PORTAL_BOARD_WISMESH_TAG = 6, PORTAL_BOARD_HELTEC_T1 = 7 };
int classMark(uint8_t board, int8_t max_dbm, uint8_t* out, int out_size, int power_mode = -1);

}  // namespace rbm
