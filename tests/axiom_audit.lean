import Lean.Elab.Command
import Lean.Util.CollectAxioms
import QuorumKit
import QuorumKit.Raft.History

/-!
# What did we check?

An axiom scan can miss a whole proof if nobody imports its file. Start
with the files on disk, find each one in Lean's environment and check
its imports. Then inspect the declarations each module contributed.
-/

open Lean

private def allowedImport (source target : Name) : Bool :=
  let foundation := Name.isPrefixOf `QuorumKit.Foundation
  let specification := Name.isPrefixOf `QuorumKit.Specification
  let raft := Name.isPrefixOf `QuorumKit.Raft
  let history := Name.isPrefixOf `QuorumKit.Raft.History

  if foundation source then foundation target
  else if specification source then foundation target || specification target
  else if history source then raft target || foundation target || specification target
  else if source == `QuorumKit then target == `QuorumKit.Raft || target == `QuorumKit.Raft.Native
  else if raft source then foundation target || (raft target && !history target && target != `QuorumKit.Raft.Native)
  else false

run_cmd do
  let env ← getEnv

  -- Check every edge. An indirect dependency crosses the same boundary.
  for path in ← System.FilePath.walkDir "lean" do
    unless path.extension == some "lean" do continue

    let source ← moduleNameOfFileName path (some "lean")
    let some idx := env.getModuleIdx? source
      | throwError "Verification missed {source}"

    unless (`QuorumKit).isPrefixOf source do
      throwError "Module {source} falls outside the QuorumKit audit"

    for dep in env.header.moduleData[idx]!.imports do
      if (`QuorumKit).isPrefixOf dep.module && !allowedImport source dep.module then
        throwError "{source} cannot import {dep.module}"

  let allowed := #[`propext, `Classical.choice, `Quot.sound]
  let mut checked : Nat := 0

  -- A file may prove a theorem in another namespace. Follow its defining module.
  for (name, _) in env.constants.toList do
    let some moduleIdx := env.getModuleIdxFor? name | continue
    if Name.isPrefixOf `QuorumKit env.header.moduleNames[moduleIdx.toNat]! then
      checked := checked + 1
      for axiomName in ← collectAxioms name do
        unless allowed.contains axiomName do
          Lean.logError m!"{name} depends on {axiomName}"

  if checked == 0 then
    throwError "No QuorumKit declarations checked"

  Lean.logInfo m!"Checked axioms for {checked} QuorumKit declarations"
