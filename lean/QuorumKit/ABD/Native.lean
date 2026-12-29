import QuorumKit.ABD
import QuorumKit.ABD.Records

/-!
# Which name should Bob copy?

A reports Steve at tag seven. B reports Gale at tag six. Let the host
keep both names. Pass the tag and peer number through the query rule
and return the peer whose bytes Bob should send back.
-/

namespace QuorumKit.ABD.Native

def group (size queries copies : UInt64) : Group :=
  ⟨List.range size.toNat, queries.toNat, copies.toNat⟩

def tag (counter writer : UInt64) : Tag := ⟨counter.toNat, writer.toNat⟩

def request (owner sequence : UInt64) : Request := ⟨owner.toNat, sequence.toNat⟩

@[export quorumkit_lean_abd_valid]
def valid (size queries copies : UInt64) : Bool :=
  (group size queries copies).valid

/-- Zero signals exhaustion. The host must save a new counter before use. -/
@[export quorumkit_lean_abd_successor]
def successor (counter reserved : UInt64) : UInt64 :=
  let fresh := Tag.next (tag counter 0) reserved.toNat 0
  if fresh.counter < 2^63 then UInt64.ofNat fresh.counter else 0

/-- Keep, replace or stop on conflicting bytes for the same tag. -/
@[export quorumkit_lean_abd_install]
def install (stored owner counter writer : UInt64) (same : Bool) : UInt8 :=
  let disk : Cell Bool := ⟨tag stored owner, true⟩
  let incoming : Cell Bool := ⟨tag counter writer, same⟩
  match disk.install incoming with
  | none => 2
  | some saved => if saved.tag = disk.tag then 0 else 1

@[export quorumkit_lean_abd_report]
def report (peer owner sequence counter writer : UInt64) : Report UInt64 :=
  ⟨request owner sequence, peer.toNat, tag counter writer, peer⟩

/-- A peer number names the row to copy. `size` asks for more replies.
Reject a bad request or voter even when Bob has only one report. -/
@[export quorumkit_lean_abd_select]
def select (size queries copies owner sequence : UInt64) (reports : Array (Report UInt64)) : UInt64 :=
  let config := group size queries copies
  let id := request owner sequence
  let answers := reports.toList

  match ABD.select config id answers with
  | some best => best.cell.value
  | none =>
    if answers.all (·.request == id) && config.eligible (answers.map (·.peer)) then size
    else 0xffff_ffff_ffff_ffff

@[export quorumkit_lean_abd_ack]
def ack (peer owner sequence counter writer floor source : UInt64) : Ack :=
  ⟨request owner sequence, peer.toNat, tag counter writer, tag floor source⟩

/-- Return the C status for success, invalid replies or a short batch. -/
@[export quorumkit_lean_abd_acknowledged]
def acknowledged (size queries copies owner sequence counter writer : UInt64) (acks : Array Ack) : UInt8 :=
  let config := group size queries copies
  let id := request owner sequence
  let wanted := tag counter writer
  let answers := acks.toList

  if ABD.acknowledged config id wanted answers then 0
  else if config.eligible (answers.map (·.peer)) && answers.all (Ack.confirms id wanted) then 2
  else 1

/-! ## Can the host release a receipt now?

A one-door write produces a save and a receipt together. Keep both in
one frame. The host can look at the save first and release the receipt
after the disk confirms it. See `History.start_saved` and `History.restart`.
-/

structure Frame where
  config : Register
  step : Step ByteArray
  save : ByteArray

/-- A new generation is the only reason to replace an image. -/
def frame (config : Register) (previous : Nat) (step : Step ByteArray) : Frame :=
  let r := step.next
  let save := if r.disk.generation = previous then ByteArray.empty
    else Record.image config r.site.peer r.disk
  ⟨config, step, save⟩

@[export quorumkit_lean_abd_open]
def openPeer (name : ByteArray) (peer size writer : UInt64) (initial encoding : ByteArray)
    (create : Bool) (generation : UInt64) (data : ByteArray) : Option Frame := do
  let writers := if writer = 0xffff_ffff_ffff_ffff then Writers.multi else .single writer.toNat
  let config : Register := ⟨name, size.toNat, writers, encoding, initial⟩
  guard (config.valid peer.toNat)

  if create then
    let fresh : Replica ByteArray := { site := config.site peer.toNat, disk := .initial initial }
    return frame config 0 { next := fresh }

  let boot ← Record.recover config peer.toNat generation.toNat data
  return frame config generation.toNat { next := boot }

@[export quorumkit_lean_abd_begin]
def start (f : Frame) (writing : Bool) (value : ByteArray) : Except Failure Frame := do
  let r := f.step.next
  let step ← r.beginCall (if writing then some value else none)
  return frame f.config r.disk.generation step

@[export quorumkit_lean_abd_receive]
def deliver (f : Frame) (sender : UInt64) (data : ByteArray) : Except Failure Frame := do
  let r := f.step.next
  let some message := Record.decode f.config sender.toNat data
    | return frame f.config r.disk.generation { next := r }

  let step ← r.receive sender.toNat message
  return frame f.config r.disk.generation step

@[export quorumkit_lean_abd_retry]
def retry (f : Frame) : Except Failure Frame :=
  let r := f.step.next
  .ok (frame f.config r.disk.generation r.retry)

/-- Match `quorumkit_abd_status`. Only a successful event owns a new frame. -/
@[export quorumkit_lean_abd_status]
def status : Except Failure Frame → UInt8
  | .ok _ => 0
  | .error .exhausted => 3
  | .error .conflict => 4
  | .error .busy => 5
  | .error .notWriter => 6
  | .error .lostReservation => 7

@[export quorumkit_lean_abd_save]
def save (f : Frame) : ByteArray := f.save

@[export quorumkit_lean_abd_generation]
def generation (f : Frame) : UInt64 :=
  if f.save.isEmpty then 0 else UInt64.ofNat f.step.next.disk.generation

private def destinations (peers : List Nat) : UInt64 :=
  peers.foldl (fun mask peer => mask ||| (1 <<< UInt64.ofNat peer)) 0

/-- The fields of `quorumkit_abd_step`, in declaration order. The C
handle owns the byte arrays until the next call. -/
@[export quorumkit_lean_abd_fields]
def fields (f : Frame) : Array UInt64 :=
  let r := f.step.next
  let phase : Nat := match r.pending with
    | .idle => 0
    | .query .. => 1
    | .copy .. => 2
  let pending := if phase = 0 then 0 else r.disk.sequence
  let started := (f.step.started.map Request.sequence).getD 0
  let (kind, completed, tag) := match f.step.completed with
    | none => (0, 0, Tag.initial)
    | some (.read id cell) => (1, id.sequence, cell.tag)
    | some (.written id tag) => (2, id.sequence, tag)
  let mask := (f.step.send.map fun out => destinations out.peers).getD 0

  #[UInt64.ofNat r.disk.cell.tag.counter, UInt64.ofNat r.disk.cell.tag.writer, UInt64.ofNat phase,
    UInt64.ofNat pending, UInt64.ofNat started, UInt64.ofNat kind, UInt64.ofNat completed,
    UInt64.ofNat tag.counter, UInt64.ofNat tag.writer, mask]

@[export quorumkit_lean_abd_packet]
def packet (f : Frame) : ByteArray :=
  match f.step.send with
  | some out => Record.packet f.config f.step.next.site.peer out.message
  | none => ByteArray.empty

@[export quorumkit_lean_abd_value]
def value (f : Frame) : ByteArray :=
  match f.step.completed with
  | some (.read _ cell) => cell.value
  | _ => ByteArray.empty

end QuorumKit.ABD.Native
