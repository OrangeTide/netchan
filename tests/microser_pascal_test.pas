{ microser_pascal_test : round-trip and edge tests for the Pascal codecs.

  microser_proto.idl is compiled to proto.pas by the build, and this drives
  the result the way microser_test.c drives the C side: every scalar wire
  type, zero-copy bytes and string, the discriminated union in each of its
  variants, a message at the maximum field number, a buffer too small to
  write into, a truncated buffer to read from, and a forward-compatible
  reader stepping over a field a newer writer added. }

{$mode objfpc}{$H+}
{$pointermath on}

program microser_pascal_test;

uses
  microser, proto;

var
  testsRun: LongInt = 0;
  testsPassed: LongInt = 0;
  curOk: Boolean;

{ Count a test and print its padded label; Check/Pass track the result. }
procedure Label52(const name: string);
var
  i: LongInt;
begin
  Inc(testsRun);
  Write('  ', name);
  for i := Length(name) to 50 do
    Write(' ');
  curOk := True;
end;

function Check(cond: Boolean; const msg: string): Boolean;
begin
  if not cond then begin
    WriteLn('FAIL: ', msg);
    curOk := False;
  end;
  Check := cond;
end;

procedure Pass;
begin
  if curOk then begin
    Inc(testsPassed);
    WriteLn('OK');
  end;
end;

{ A stable place to point a bytes/string field: pointers into these outlive
  the calls that use them. }
const
  blobData: array[0..3] of Byte = ($01, $02, $03, $04);

procedure TestEveryScalar;
var
  buf: array[0..255] of Byte;
  nm: ShortString;
  a, b: TEverything;
  n: LongInt;
begin
  Label52('every scalar type round-trips');
  nm := 'microser';
  FillChar(a, SizeOf(a), 0);
  a.u8v := $ff; a.i8v := -128;
  a.u16v := $beef; a.i16v := -32768;
  a.u32v := $deadbeef; a.i32v := LongInt($80000000);
  a.u64v := QWord($feedfacecafebeef); a.i64v := Int64($8000000000000000);
  a.blob := @blobData[0]; a.blob_len := 4;
  a.name := @nm[1]; a.name_len := 8;

  n := EverythingEncode(a, @buf[0], SizeOf(buf));
  if not Check(n > 0, 'encode failed') then exit;
  if not Check(EverythingDecode(b, @buf[0], n) = n, 'decode did not consume all') then exit;
  if not Check((b.u8v = a.u8v) and (b.i8v = a.i8v), '8-bit mismatch') then exit;
  if not Check((b.u16v = a.u16v) and (b.i16v = a.i16v), '16-bit mismatch') then exit;
  if not Check((b.u32v = a.u32v) and (b.i32v = a.i32v), '32-bit mismatch') then exit;
  if not Check((b.u64v = a.u64v) and (b.i64v = a.i64v), '64-bit mismatch') then exit;
  if not Check((b.blob_len = 4) and (CompareByte(b.blob^, a.blob^, 4) = 0), 'bytes mismatch') then exit;
  if not Check((b.name_len = 8) and (CompareByte(b.name^, a.name^, 8) = 0), 'string mismatch') then exit;
  Pass;
end;

procedure TestZeroCopy;
var
  buf: array[0..63] of Byte;
  xy: ShortString;
  z: ShortString;
  a, b: TEverything;
  n: LongInt;
  lo, hi, p: PtrUInt;
begin
  Label52('bytes and string decode into the source buffer');
  xy := 'xy'; z := 'z';
  FillChar(a, SizeOf(a), 0);
  a.blob := @xy[1]; a.blob_len := 2;
  a.name := @z[1]; a.name_len := 1;
  n := EverythingEncode(a, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EverythingDecode(b, @buf[0], n) > 0), 'codec failed') then exit;
  lo := PtrUInt(@buf[0]);
  hi := lo + PtrUInt(n);
  p := PtrUInt(b.blob);
  if not Check((p >= lo) and (p < hi), 'bytes not a view into buf') then exit;
  p := PtrUInt(b.name);
  if not Check((p >= lo) and (p < hi), 'string not a view into buf') then exit;
  Pass;
end;

procedure TestEmptyFields;
var
  buf: array[0..63] of Byte;
  a, b: TEverything;
  n: LongInt;
begin
  Label52('zero-length bytes and string round-trip');
  FillChar(a, SizeOf(a), 0);
  a.blob_len := 0; a.name_len := 0;
  n := EverythingEncode(a, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EverythingDecode(b, @buf[0], n) > 0), 'codec failed') then exit;
  if not Check((b.blob_len = 0) and (b.name_len = 0), 'lengths not zero') then exit;
  Pass;
end;

procedure TestUnionVariants;
var
  buf: array[0..63] of Byte;
  outm, inm, ping, data: TEvent;
  n: LongInt;
begin
  Label52('each union variant round-trips');
  FillChar(ping, SizeOf(ping), 0);
  ping.at := 100; ping.kind := KIND_PING; ping.seq := 42;
  FillChar(data, SizeOf(data), 0);
  data.at := 200; data.kind := KIND_DATA; data.length := 3;
  data.payload := @blobData[0]; data.payload_len := 3;

  n := EventEncode(ping, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EventDecode(inm, @buf[0], n) > 0), 'Ping codec failed') then exit;
  if not Check((inm.kind = KIND_PING) and (inm.seq = 42) and (inm.at = 100), 'Ping fields wrong') then exit;

  n := EventEncode(data, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EventDecode(inm, @buf[0], n) > 0), 'Data codec failed') then exit;
  if not Check((inm.kind = KIND_DATA) and (inm.length = 3) and (inm.payload_len = 3), 'Data fields wrong') then exit;

  FillChar(outm, SizeOf(outm), 0);
  outm.at := 300; outm.kind := KIND_BYE; outm.reason := 7;
  n := EventEncode(outm, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EventDecode(inm, @buf[0], n) > 0), 'Bye codec failed') then exit;
  if not Check((inm.kind = KIND_BYE) and (inm.reason = 7), 'Bye fields wrong') then exit;
  Pass;
end;

procedure TestUnionUnsetFieldsZero;
var
  buf: array[0..63] of Byte;
  ping, inm: TEvent;
  n: LongInt;
begin
  Label52('fields of other variants decode to zero');
  FillChar(ping, SizeOf(ping), 0);
  ping.at := 1; ping.kind := KIND_PING; ping.seq := 9;
  n := EventEncode(ping, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EventDecode(inm, @buf[0], n) > 0), 'codec failed') then exit;
  if not Check((inm.length = 0) and (inm.payload_len = 0) and (inm.reason = 0),
               'an unwritten variant field was not zero') then exit;
  Pass;
end;

procedure TestMaxFieldNumber;
var
  buf: array[0..15] of Byte;
  a, b: TEdge;
  n: LongInt;
begin
  Label52('a field at number 31 round-trips');
  FillChar(a, SizeOf(a), 0);
  a.top := $01020304;
  n := EdgeEncode(a, @buf[0], SizeOf(buf));
  if not Check((n > 0) and (EdgeDecode(b, @buf[0], n) > 0), 'codec failed') then exit;
  if not Check(b.top = a.top, 'value mismatch') then exit;
  Pass;
end;

procedure TestWriteOverflow;
var
  small: array[0..7] of Byte;
  txt: ShortString;
  a: TEverything;
begin
  Label52('a short output buffer returns -1, not an overrun');
  txt := 'this will not fit';
  FillChar(a, SizeOf(a), 0);
  a.name := @txt[1]; a.name_len := 17;
  if not Check(EverythingEncode(a, @small[0], SizeOf(small)) = -1,
               'encode did not report overflow') then exit;
  Pass;
end;

procedure TestReadTruncated;
var
  buf: array[0..255] of Byte;
  nm: ShortString;
  a, b: TEverything;
  n: LongInt;
begin
  Label52('a truncated input returns -1');
  nm := 'microser';
  FillChar(a, SizeOf(a), 0);
  a.blob := @blobData[0]; a.blob_len := 4;
  a.name := @nm[1]; a.name_len := 8;
  n := EverythingEncode(a, @buf[0], SizeOf(buf));
  if not Check(n > 4, 'setup encode failed') then exit;
  { The 2-byte length prefix says the body is longer than we now supply. }
  if not Check(EverythingDecode(b, @buf[0], n - 3) = -1,
               'decode accepted a truncated body') then exit;
  Pass;
end;

procedure TestForwardCompatSkip;
var
  buf: array[0..127] of Byte;
  skip: ShortString;
  b: TEverything;
  pos: LongInt;
begin
  Label52('a reader skips a field it does not know');
  skip := 'skip';
  pos := 2;
  pos := MsWriteTagU32(@buf[0], pos, SizeOf(buf), 5, $cafef00d);     { u32v }
  pos := MsWriteTagU8(@buf[0], pos, SizeOf(buf), 15, $11);           { unknown 8 }
  pos := MsWriteTagU16(@buf[0], pos, SizeOf(buf), 16, $2222);        { unknown 16 }
  pos := MsWriteTagU32(@buf[0], pos, SizeOf(buf), 17, $33333333);    { unknown 32 }
  pos := MsWriteTagU64(@buf[0], pos, SizeOf(buf), 18, QWord($44));   { unknown 64 }
  pos := MsWriteTagBytes(@buf[0], pos, SizeOf(buf), 19, @skip[1], 4);{ unknown bytes }
  pos := MsWriteTagU8(@buf[0], pos, SizeOf(buf), 1, $77);            { u8v }
  if not Check(pos > 0, 'hand-build overran') then exit;

  buf[0] := Byte((pos - 2) and $ff);
  buf[1] := Byte(((pos - 2) shr 8) and $ff);

  if not Check(EverythingDecode(b, @buf[0], pos) = pos, 'decode failed on skips') then exit;
  if not Check(b.u32v = $cafef00d, 'known u32 field lost across skips') then exit;
  if not Check(b.u8v = $77, 'known u8 field after the skips was lost') then exit;
  Pass;
end;

procedure TestDispatchRoundTrip;
var
  buf: array[0..127] of Byte;
  m: TProtoMsg;
  e: TEdge;
  ev: TEvent;
  n: LongInt;
begin
  Label52('dispatch encodes a tag and decodes the right variant');
  FillChar(e, SizeOf(e), 0);
  e.top := $abcd1234;
  FillChar(ev, SizeOf(ev), 0);
  ev.at := 5; ev.kind := KIND_PING; ev.seq := 99;

  n := ProtoEncodeEdge(@buf[0], SizeOf(buf), e);
  if not Check(n > 0, 'encode failed') then exit;
  if not Check(buf[0] = PROTO_EDGE, 'wrong tag byte on the wire') then exit;
  if not Check(ProtoMsgType(@buf[0], n) = PROTO_EDGE, 'msg_type read the wrong tag') then exit;
  if not Check(ProtoDecode(@buf[0], n, m) = n, 'decode did not consume the frame') then exit;
  if not Check(m.MsgType = PROTO_EDGE, 'decoded the wrong type') then exit;
  if not Check(m.Edge.top = e.top, 'payload lost through dispatch') then exit;

  n := ProtoEncodeEvent(@buf[0], SizeOf(buf), ev);
  if not Check((n > 0) and (ProtoDecode(@buf[0], n, m) = n), 'Event through dispatch') then exit;
  if not Check((m.MsgType = PROTO_EVENT) and (m.Event.seq = 99), 'Event payload wrong') then exit;
  Pass;
end;

procedure TestDispatchUnknownTag;
var
  frame: array[0..2] of Byte = (200, $00, $00);
  m: TProtoMsg;
begin
  Label52('an unknown message type is skipped, not an error');
  if not Check(ProtoDecode(@frame[0], SizeOf(frame), m) = 3,
               'unknown message not consumed by its length prefix') then exit;
  if not Check(m.MsgType = PROTO_NONE, 'unknown tag did not report PROTO_NONE') then exit;
  { A tag with no body at all is malformed. }
  if not Check(ProtoDecode(@frame[0], 1, m) = -1, 'a bodiless frame was accepted') then exit;
  Pass;
end;

begin
  WriteLn('microser pascal tests:');

  TestEveryScalar;
  TestZeroCopy;
  TestEmptyFields;
  TestUnionVariants;
  TestUnionUnsetFieldsZero;
  TestMaxFieldNumber;
  TestWriteOverflow;
  TestReadTruncated;
  TestForwardCompatSkip;
  TestDispatchRoundTrip;
  TestDispatchUnknownTag;

  WriteLn;
  WriteLn(testsPassed, '/', testsRun, ' tests passed');
  if testsPassed = testsRun then
    Halt(0)
  else
    Halt(1);
end.
