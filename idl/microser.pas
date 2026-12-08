{ microser : tagged message serialisation with no heap and no dependencies.

  The Free Pascal twin of microser.h. The wire format is identical, byte for
  byte, so a message a C peer encodes a Pascal peer decodes and the reverse.

  A field is a tag byte followed by its value. The tag packs a field number
  and a wire type, which is what lets a reader skip a field it has never heard
  of and carry on:

    tag = (field shl 3) or wire

    wire 0   1 byte      uint8, int8
    wire 1   2 bytes     uint16, int16, little-endian
    wire 2   4 bytes     uint32, int32, little-endian
    wire 3   8 bytes     uint64, int64, little-endian
    wire 4   uint16le length, then that many bytes    bytes, string

  Field numbers run from 1 to 31. Every function takes an explicit buffer and
  length and returns the new position, or MS_ERR when the buffer is too small.
  Nothing here allocates, and a decoded bytes or string field points into the
  caller's buffer rather than a copy of it, so it stays valid only as long as
  that buffer. Buffers are PByte so the generated units can address them the
  way the C header does, byte by byte. }

{$mode objfpc}{$H+}
{$pointermath on}

unit microser;

interface

const
  { No MS_OK: every call returns a buffer position, and 0 is a valid one. The
    failure value is the only one that needs a name. Mirrors microser.h, whose
    constants this unit keeps spelled the same so the two read as one format. }
  MS_ERR = -1;

  MS_WIRE_8     = 0;
  MS_WIRE_16    = 1;
  MS_WIRE_32    = 2;
  MS_WIRE_64    = 3;
  MS_WIRE_BYTES = 4;

{ ---- Writing: each returns the new position, or MS_ERR on overrun ---- }

function MsWriteTagU8(buf: PByte; pos, len: LongInt; field, val: Byte): LongInt;
function MsWriteTagI8(buf: PByte; pos, len: LongInt; field: Byte; val: ShortInt): LongInt;
function MsWriteTagU16(buf: PByte; pos, len: LongInt; field: Byte; val: Word): LongInt;
function MsWriteTagI16(buf: PByte; pos, len: LongInt; field: Byte; val: SmallInt): LongInt;
function MsWriteTagU32(buf: PByte; pos, len: LongInt; field: Byte; val: LongWord): LongInt;
function MsWriteTagI32(buf: PByte; pos, len: LongInt; field: Byte; val: LongInt): LongInt;
function MsWriteTagU64(buf: PByte; pos, len: LongInt; field: Byte; val: QWord): LongInt;
function MsWriteTagI64(buf: PByte; pos, len: LongInt; field: Byte; val: Int64): LongInt;
function MsWriteTagBytes(buf: PByte; pos, len: LongInt; field: Byte; data: PByte; dlen: Word): LongInt;

{ ---- Reading: each returns the new position, or MS_ERR past end ---- }

function MsReadU8(buf: PByte; pos, bufEnd: LongInt; out val: Byte): LongInt;
function MsReadI8(buf: PByte; pos, bufEnd: LongInt; out val: ShortInt): LongInt;
function MsReadU16(buf: PByte; pos, bufEnd: LongInt; out val: Word): LongInt;
function MsReadI16(buf: PByte; pos, bufEnd: LongInt; out val: SmallInt): LongInt;
function MsReadU32(buf: PByte; pos, bufEnd: LongInt; out val: LongWord): LongInt;
function MsReadI32(buf: PByte; pos, bufEnd: LongInt; out val: LongInt): LongInt;
function MsReadU64(buf: PByte; pos, bufEnd: LongInt; out val: QWord): LongInt;
function MsReadI64(buf: PByte; pos, bufEnd: LongInt; out val: Int64): LongInt;

{ The data pointer is into buf rather than a copy, so it lives exactly as long
  as buf does. Fails if the field runs past end or is longer than dmax. }
function MsReadBytes(buf: PByte; pos, bufEnd: LongInt; out data: PByte; dmax: Word; out outLen: Word): LongInt;

{ Step over a field this reader does not know about. The wire type in the tag
  says how big the value is even when the field number means nothing here. }
function MsSkip(buf: PByte; pos, bufEnd: LongInt; wire: Byte): LongInt;

implementation

function MsWriteTagU8(buf: PByte; pos, len: LongInt; field, val: Byte): LongInt;
begin
  if pos + 2 > len then exit(MS_ERR);
  buf[pos] := (field shl 3) or MS_WIRE_8;
  buf[pos + 1] := val;
  Result := pos + 2;
end;

function MsWriteTagI8(buf: PByte; pos, len: LongInt; field: Byte; val: ShortInt): LongInt;
begin
  Result := MsWriteTagU8(buf, pos, len, field, Byte(val));
end;

function MsWriteTagU16(buf: PByte; pos, len: LongInt; field: Byte; val: Word): LongInt;
begin
  if pos + 3 > len then exit(MS_ERR);
  buf[pos] := (field shl 3) or MS_WIRE_16;
  buf[pos + 1] := Byte(val and $ff);
  buf[pos + 2] := Byte((val shr 8) and $ff);
  Result := pos + 3;
end;

function MsWriteTagI16(buf: PByte; pos, len: LongInt; field: Byte; val: SmallInt): LongInt;
begin
  Result := MsWriteTagU16(buf, pos, len, field, Word(val));
end;

function MsWriteTagU32(buf: PByte; pos, len: LongInt; field: Byte; val: LongWord): LongInt;
begin
  if pos + 5 > len then exit(MS_ERR);
  buf[pos] := (field shl 3) or MS_WIRE_32;
  buf[pos + 1] := Byte(val and $ff);
  buf[pos + 2] := Byte((val shr 8) and $ff);
  buf[pos + 3] := Byte((val shr 16) and $ff);
  buf[pos + 4] := Byte((val shr 24) and $ff);
  Result := pos + 5;
end;

function MsWriteTagI32(buf: PByte; pos, len: LongInt; field: Byte; val: LongInt): LongInt;
begin
  Result := MsWriteTagU32(buf, pos, len, field, LongWord(val));
end;

function MsWriteTagU64(buf: PByte; pos, len: LongInt; field: Byte; val: QWord): LongInt;
var
  i: LongInt;
begin
  if pos + 9 > len then exit(MS_ERR);
  buf[pos] := (field shl 3) or MS_WIRE_64;
  for i := 0 to 7 do
    buf[pos + 1 + i] := Byte((val shr (i * 8)) and $ff);
  Result := pos + 9;
end;

function MsWriteTagI64(buf: PByte; pos, len: LongInt; field: Byte; val: Int64): LongInt;
begin
  Result := MsWriteTagU64(buf, pos, len, field, QWord(val));
end;

function MsWriteTagBytes(buf: PByte; pos, len: LongInt; field: Byte; data: PByte; dlen: Word): LongInt;
begin
  if pos + 3 + dlen > len then exit(MS_ERR);
  buf[pos] := (field shl 3) or MS_WIRE_BYTES;
  buf[pos + 1] := Byte(dlen and $ff);
  buf[pos + 2] := Byte((dlen shr 8) and $ff);
  if dlen > 0 then
    Move(data^, (buf + pos + 3)^, dlen);
  Result := pos + 3 + dlen;
end;

function MsReadU8(buf: PByte; pos, bufEnd: LongInt; out val: Byte): LongInt;
begin
  if pos + 1 > bufEnd then exit(MS_ERR);
  val := buf[pos];
  Result := pos + 1;
end;

function MsReadI8(buf: PByte; pos, bufEnd: LongInt; out val: ShortInt): LongInt;
var
  tmp: Byte;
begin
  Result := MsReadU8(buf, pos, bufEnd, tmp);
  if Result >= 0 then
    val := ShortInt(tmp);
end;

function MsReadU16(buf: PByte; pos, bufEnd: LongInt; out val: Word): LongInt;
begin
  if pos + 2 > bufEnd then exit(MS_ERR);
  val := Word(buf[pos]) or (Word(buf[pos + 1]) shl 8);
  Result := pos + 2;
end;

function MsReadI16(buf: PByte; pos, bufEnd: LongInt; out val: SmallInt): LongInt;
var
  tmp: Word;
begin
  Result := MsReadU16(buf, pos, bufEnd, tmp);
  if Result >= 0 then
    val := SmallInt(tmp);
end;

function MsReadU32(buf: PByte; pos, bufEnd: LongInt; out val: LongWord): LongInt;
begin
  if pos + 4 > bufEnd then exit(MS_ERR);
  val := LongWord(buf[pos])
      or (LongWord(buf[pos + 1]) shl 8)
      or (LongWord(buf[pos + 2]) shl 16)
      or (LongWord(buf[pos + 3]) shl 24);
  Result := pos + 4;
end;

function MsReadI32(buf: PByte; pos, bufEnd: LongInt; out val: LongInt): LongInt;
var
  tmp: LongWord;
begin
  Result := MsReadU32(buf, pos, bufEnd, tmp);
  if Result >= 0 then
    val := LongInt(tmp);
end;

function MsReadU64(buf: PByte; pos, bufEnd: LongInt; out val: QWord): LongInt;
var
  v: QWord;
  i: LongInt;
begin
  if pos + 8 > bufEnd then exit(MS_ERR);
  v := 0;
  for i := 0 to 7 do
    v := v or (QWord(buf[pos + i]) shl (i * 8));
  val := v;
  Result := pos + 8;
end;

function MsReadI64(buf: PByte; pos, bufEnd: LongInt; out val: Int64): LongInt;
var
  tmp: QWord;
begin
  Result := MsReadU64(buf, pos, bufEnd, tmp);
  if Result >= 0 then
    val := Int64(tmp);
end;

function MsReadBytes(buf: PByte; pos, bufEnd: LongInt; out data: PByte; dmax: Word; out outLen: Word): LongInt;
var
  dlen: Word;
begin
  if pos + 2 > bufEnd then exit(MS_ERR);
  dlen := Word(buf[pos]) or (Word(buf[pos + 1]) shl 8);
  pos := pos + 2;
  if (pos + dlen > bufEnd) or (dlen > dmax) then exit(MS_ERR);
  data := buf + pos;
  outLen := dlen;
  Result := pos + dlen;
end;

function MsSkip(buf: PByte; pos, bufEnd: LongInt; wire: Byte): LongInt;
const
  sizes: array[0..3] of LongInt = (1, 2, 4, 8);
var
  blen: Word;
begin
  if wire <= MS_WIRE_64 then begin
    pos := pos + sizes[wire];
    if pos <= bufEnd then Result := pos else Result := MS_ERR;
    exit;
  end;
  if wire = MS_WIRE_BYTES then begin
    if pos + 2 > bufEnd then exit(MS_ERR);
    blen := Word(buf[pos]) or (Word(buf[pos + 1]) shl 8);
    pos := pos + 2 + blen;
    if pos <= bufEnd then Result := pos else Result := MS_ERR;
    exit;
  end;
  Result := MS_ERR;
end;

end.
