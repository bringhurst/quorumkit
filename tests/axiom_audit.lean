import Lean.Elab.Command
import Lean.Util.CollectAxioms
import QuorumKit
import QuorumKit.ElectionHistory

open Lean

run_cmd do
  let env ← getEnv
  let allowed := #[`propext, `Classical.choice, `Quot.sound]
  let mut checked : Nat := 0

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
