{ microser_golden : emit the canonical encoded frames as hex.

  The Pascal twin of microser_golden.c. It encodes the identical message set
  with identical values and prints the identical labels, so diffing the two
  programs' output tests that the C and Pascal microser codecs agree on the
  wire, byte for byte. Running each on x86-64 and on arm32 under qemu and
  diffing all four proves the format is independent of language and CPU. }

{$mode objfpc}{$H+}
{$pointermath on}

program microser_golden;

uses
  microser, proto;

const
  blobData: array[0..3] of Byte = ($01, $02, $03, $04);

procedure Emit(const lbl: string; buf: PByte; n: LongInt);
const
  hexDigits: array[0..15] of Char = '0123456789abcdef';
var
  i: LongInt;
begin
  Write(lbl, ' ');
  if n < 0 then begin
    WriteLn('ERR');
    exit;
  end;
  for i := 0 to n - 1 do
    Write(hexDigits[buf[i] shr 4], hexDigits[buf[i] and $0f]);
  WriteLn;
end;

var
  buf: array[0..255] of Byte;
  n: LongInt;
  e: TEverything;
  ping, data, bye: TEvent;
  edge: TEdge;
  nm, payl: ShortString;
begin
  nm := 'microser';
  payl := 'abc';

  FillChar(e, SizeOf(e), 0);
  e.u8v := $ff; e.i8v := -128;
  e.u16v := $beef; e.i16v := -32768;
  e.u32v := $deadbeef; e.i32v := LongInt($80000000);
  e.u64v := QWord($feedfacecafebeef); e.i64v := Int64($8000000000000000);
  e.blob := @blobData[0]; e.blob_len := 4;
  e.name := @nm[1]; e.name_len := 8;

  FillChar(ping, SizeOf(ping), 0);
  ping.at := 100; ping.kind := KIND_PING; ping.seq := 42;

  FillChar(data, SizeOf(data), 0);
  data.at := 200; data.kind := KIND_DATA; data.length := 3;
  data.payload := @payl[1]; data.payload_len := 3;

  FillChar(bye, SizeOf(bye), 0);
  bye.at := 300; bye.kind := KIND_BYE; bye.reason := 7;

  FillChar(edge, SizeOf(edge), 0);
  edge.top := $01020304;

  n := EverythingEncode(e, @buf[0], SizeOf(buf));
  Emit('everything', @buf[0], n);
  n := EventEncode(ping, @buf[0], SizeOf(buf));
  Emit('event_ping', @buf[0], n);
  n := EventEncode(data, @buf[0], SizeOf(buf));
  Emit('event_data', @buf[0], n);
  n := EventEncode(bye, @buf[0], SizeOf(buf));
  Emit('event_bye', @buf[0], n);
  n := EdgeEncode(edge, @buf[0], SizeOf(buf));
  Emit('edge', @buf[0], n);

  n := ProtoEncodeEdge(@buf[0], SizeOf(buf), edge);
  Emit('dispatch_edge', @buf[0], n);
  n := ProtoEncodeEvent(@buf[0], SizeOf(buf), ping);
  Emit('dispatch_event_ping', @buf[0], n);
end.
