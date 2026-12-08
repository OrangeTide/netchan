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

  Field numbers run from 1 to 31. A whole message sits behind a two-byte
  little-endian length prefix.

  Everything works through a TMsCursor: a buffer, its capacity, a position,
  and a sticky error flag. Once a write would overflow or a read would run
  past the end, Err stays set and every later call is a cheap no-op, so a
  caller writes or reads a whole message and checks Err once at the end rather
  than after every field. Nothing here allocates, and a decoded bytes or
  string field points into the cursor's buffer rather than a copy of it, so it
  stays valid only as long as that buffer. }

{$mode objfpc}{$H+}
{$pointermath on}

unit microser;

interface

const
  { No MS_OK: a codec returns a buffer position, and 0 is a valid one. The
    failure value is the only one that needs a name. Mirrors microser.h, whose
    constants this unit keeps spelled the same so the two read as one format. }
  MS_ERR = -1;

  MS_WIRE_8     = 0;
  MS_WIRE_16    = 1;
  MS_WIRE_32    = 2;
  MS_WIRE_64    = 3;
  MS_WIRE_BYTES = 4;

type
  { Buf, Cap, Pos and Err are public: generated code reserves the length
    prefix through MsBeginMessage/MsEndMessage and reads Pos back as the
    encoded length, and Err is the one thing a caller checks at the end. }
  TMsCursor = record
    Buf: PByte;      { base of the buffer                    }
    Cap: LongInt;    { bytes available from the base          }
    Pos: LongInt;    { next byte to read or write             }
    Err: Boolean;    { sticky: set on overflow or underrun    }
  end;

procedure MsInit(out c: TMsCursor; buf: PByte; cap: LongInt);

{ ---- Encode framing ---- }

{ Reserve the two-byte length prefix at the front of the message. }
procedure MsBeginMessage(var c: TMsCursor);
{ Backfill the length prefix and return the encoded length, or MS_ERR if any
  write along the way overflowed. }
function MsEndMessage(var c: TMsCursor): LongInt;

{ ---- Encode fields ---- }

procedure MsPutTagU8(var c: TMsCursor; field, val: Byte);
procedure MsPutTagI8(var c: TMsCursor; field: Byte; val: ShortInt);
procedure MsPutTagU16(var c: TMsCursor; field: Byte; val: Word);
procedure MsPutTagI16(var c: TMsCursor; field: Byte; val: SmallInt);
procedure MsPutTagU32(var c: TMsCursor; field: Byte; val: LongWord);
procedure MsPutTagI32(var c: TMsCursor; field: Byte; val: LongInt);
procedure MsPutTagU64(var c: TMsCursor; field: Byte; val: QWord);
procedure MsPutTagI64(var c: TMsCursor; field: Byte; val: Int64);
procedure MsPutTagBytes(var c: TMsCursor; field: Byte; data: PByte; dlen: Word);

{ ---- Decode framing ---- }

{ Read the length prefix and bound the cursor to the message body. Returns
  False and sets Err if the frame is too short or claims a body past the end. }
function MsOpenMessage(var c: TMsCursor): Boolean;
{ True while the body has another field and no error has occurred. }
function MsMore(var c: TMsCursor): Boolean;
{ Read the next tag byte. }
function MsNextTag(var c: TMsCursor): Byte;

{ ---- Decode fields ---- }

function MsGetU8(var c: TMsCursor): Byte;
function MsGetI8(var c: TMsCursor): ShortInt;
function MsGetU16(var c: TMsCursor): Word;
function MsGetI16(var c: TMsCursor): SmallInt;
function MsGetU32(var c: TMsCursor): LongWord;
function MsGetI32(var c: TMsCursor): LongInt;
function MsGetU64(var c: TMsCursor): QWord;
function MsGetI64(var c: TMsCursor): Int64;

{ The data pointer is into the cursor's buffer rather than a copy, so it lives
  exactly as long as that buffer does. Sets Err if the field runs past the end
  or is longer than dmax. }
procedure MsGetBytes(var c: TMsCursor; out data: PByte; dmax: Word; out len: Word);

{ Step over a field this reader has no field number for. The wire type says
  how big the value is even when the number means nothing here. }
procedure MsSkipWire(var c: TMsCursor; wire: Byte);

implementation

procedure MsInit(out c: TMsCursor; buf: PByte; cap: LongInt);
begin
  c.Buf := buf;
  c.Cap := cap;
  c.Pos := 0;
  c.Err := False;
end;

{ ---- Encode framing ---- }

procedure MsBeginMessage(var c: TMsCursor);
begin
  if c.Err then exit;
  if c.Cap < 2 then begin
    c.Err := True;
    exit;
  end;
  c.Pos := 2;
end;

function MsEndMessage(var c: TMsCursor): LongInt;
var
  body: LongInt;
begin
  if c.Err or (c.Cap < 2) then exit(MS_ERR);
  body := c.Pos - 2;
  c.Buf[0] := Byte(body and $ff);
  c.Buf[1] := Byte((body shr 8) and $ff);
  Result := c.Pos;
end;

{ ---- Encode fields ---- }

procedure MsPutTagU8(var c: TMsCursor; field, val: Byte);
begin
  if c.Err then exit;
  if c.Pos + 2 > c.Cap then begin
    c.Err := True;
    exit;
  end;
  c.Buf[c.Pos] := (field shl 3) or MS_WIRE_8;
  c.Buf[c.Pos + 1] := val;
  Inc(c.Pos, 2);
end;

procedure MsPutTagI8(var c: TMsCursor; field: Byte; val: ShortInt);
begin
  MsPutTagU8(c, field, Byte(val));
end;

procedure MsPutTagU16(var c: TMsCursor; field: Byte; val: Word);
begin
  if c.Err then exit;
  if c.Pos + 3 > c.Cap then begin
    c.Err := True;
    exit;
  end;
  c.Buf[c.Pos] := (field shl 3) or MS_WIRE_16;
  c.Buf[c.Pos + 1] := Byte(val and $ff);
  c.Buf[c.Pos + 2] := Byte((val shr 8) and $ff);
  Inc(c.Pos, 3);
end;

procedure MsPutTagI16(var c: TMsCursor; field: Byte; val: SmallInt);
begin
  MsPutTagU16(c, field, Word(val));
end;

procedure MsPutTagU32(var c: TMsCursor; field: Byte; val: LongWord);
begin
  if c.Err then exit;
  if c.Pos + 5 > c.Cap then begin
    c.Err := True;
    exit;
  end;
  c.Buf[c.Pos] := (field shl 3) or MS_WIRE_32;
  c.Buf[c.Pos + 1] := Byte(val and $ff);
  c.Buf[c.Pos + 2] := Byte((val shr 8) and $ff);
  c.Buf[c.Pos + 3] := Byte((val shr 16) and $ff);
  c.Buf[c.Pos + 4] := Byte((val shr 24) and $ff);
  Inc(c.Pos, 5);
end;

procedure MsPutTagI32(var c: TMsCursor; field: Byte; val: LongInt);
begin
  MsPutTagU32(c, field, LongWord(val));
end;

procedure MsPutTagU64(var c: TMsCursor; field: Byte; val: QWord);
var
  i: LongInt;
begin
  if c.Err then exit;
  if c.Pos + 9 > c.Cap then begin
    c.Err := True;
    exit;
  end;
  c.Buf[c.Pos] := (field shl 3) or MS_WIRE_64;
  for i := 0 to 7 do
    c.Buf[c.Pos + 1 + i] := Byte((val shr (i * 8)) and $ff);
  Inc(c.Pos, 9);
end;

procedure MsPutTagI64(var c: TMsCursor; field: Byte; val: Int64);
begin
  MsPutTagU64(c, field, QWord(val));
end;

procedure MsPutTagBytes(var c: TMsCursor; field: Byte; data: PByte; dlen: Word);
begin
  if c.Err then exit;
  if c.Pos + 3 + dlen > c.Cap then begin
    c.Err := True;
    exit;
  end;
  c.Buf[c.Pos] := (field shl 3) or MS_WIRE_BYTES;
  c.Buf[c.Pos + 1] := Byte(dlen and $ff);
  c.Buf[c.Pos + 2] := Byte((dlen shr 8) and $ff);
  if dlen > 0 then
    Move(data^, (c.Buf + c.Pos + 3)^, dlen);
  Inc(c.Pos, 3 + dlen);
end;

{ ---- Decode framing ---- }

function MsOpenMessage(var c: TMsCursor): Boolean;
var
  bodyEnd: LongInt;
begin
  if c.Err then exit(False);
  if c.Cap < 2 then begin
    c.Err := True;
    exit(False);
  end;
  bodyEnd := LongInt(Word(c.Buf[0]) or (Word(c.Buf[1]) shl 8)) + 2;
  if bodyEnd > c.Cap then begin
    c.Err := True;
    exit(False);
  end;
  c.Cap := bodyEnd;   { bound every read to the message body }
  c.Pos := 2;
  Result := True;
end;

function MsMore(var c: TMsCursor): Boolean;
begin
  Result := (not c.Err) and (c.Pos < c.Cap);
end;

function MsNextTag(var c: TMsCursor): Byte;
begin
  Result := MsGetU8(c);
end;

{ ---- Decode fields ---- }

function MsGetU8(var c: TMsCursor): Byte;
begin
  if c.Err or (c.Pos + 1 > c.Cap) then begin
    c.Err := True;
    exit(0);
  end;
  Result := c.Buf[c.Pos];
  Inc(c.Pos);
end;

function MsGetI8(var c: TMsCursor): ShortInt;
begin
  Result := ShortInt(MsGetU8(c));
end;

function MsGetU16(var c: TMsCursor): Word;
var
  lo, hi: Byte;
begin
  lo := MsGetU8(c);
  hi := MsGetU8(c);
  Result := Word(lo) or (Word(hi) shl 8);
end;

function MsGetI16(var c: TMsCursor): SmallInt;
begin
  Result := SmallInt(MsGetU16(c));
end;

function MsGetU32(var c: TMsCursor): LongWord;
var
  lo, hi: Word;
begin
  lo := MsGetU16(c);
  hi := MsGetU16(c);
  Result := LongWord(lo) or (LongWord(hi) shl 16);
end;

function MsGetI32(var c: TMsCursor): LongInt;
begin
  Result := LongInt(MsGetU32(c));
end;

function MsGetU64(var c: TMsCursor): QWord;
var
  lo, hi: LongWord;
begin
  lo := MsGetU32(c);
  hi := MsGetU32(c);
  Result := QWord(lo) or (QWord(hi) shl 32);
end;

function MsGetI64(var c: TMsCursor): Int64;
begin
  Result := Int64(MsGetU64(c));
end;

procedure MsGetBytes(var c: TMsCursor; out data: PByte; dmax: Word; out len: Word);
var
  dlen: Word;
begin
  data := nil;
  len := 0;
  if c.Err or (c.Pos + 2 > c.Cap) then begin
    c.Err := True;
    exit;
  end;
  dlen := Word(c.Buf[c.Pos]) or (Word(c.Buf[c.Pos + 1]) shl 8);
  Inc(c.Pos, 2);
  if (c.Pos + dlen > c.Cap) or (dlen > dmax) then begin
    c.Err := True;
    exit;
  end;
  data := c.Buf + c.Pos;
  len := dlen;
  Inc(c.Pos, dlen);
end;

procedure MsSkipWire(var c: TMsCursor; wire: Byte);
const
  sizes: array[0..3] of LongInt = (1, 2, 4, 8);
var
  blen: Word;
begin
  if c.Err then exit;
  if wire <= MS_WIRE_64 then begin
    if c.Pos + sizes[wire] > c.Cap then
      c.Err := True
    else
      Inc(c.Pos, sizes[wire]);
    exit;
  end;
  if wire = MS_WIRE_BYTES then begin
    if c.Pos + 2 > c.Cap then begin
      c.Err := True;
      exit;
    end;
    blen := Word(c.Buf[c.Pos]) or (Word(c.Buf[c.Pos + 1]) shl 8);
    Inc(c.Pos, 2);
    if c.Pos + blen > c.Cap then
      c.Err := True
    else
      Inc(c.Pos, blen);
    exit;
  end;
  c.Err := True;   { wire types 5 to 7 are not defined }
end;

end.
