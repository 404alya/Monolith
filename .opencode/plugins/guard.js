// Sends every shell command of an OpenCode session through build/run-sh.o (docs/code/run-sh.md): a refused
// command throws, so it never runs and the model reads why; an allowed one is replaced by `run-sh.o -c '...'`.
// When the guard can't be asked, the command is refused too. And when this file doesn't load (OpenCode skips
// a broken plugin without a word), nothing is wrapped and opencode.json's rules deny every shell command.
// Reference: docs/ai-programs.md
import { spawnSync } from "node:child_process"
import { dirname } from "node:path"

const BLOCKED = "run-sh: build/run-sh.o is missing or failed, so every shell command is blocked; build it with ./build.sh --tools run-sh"

// The main checkout, also from a worktree (which has no build/ of its own)
function mainCheckout(directory) {
  const git = spawnSync("git", ["-C", directory, "rev-parse", "--path-format=absolute", "--git-common-dir"], { encoding: "utf8" })
  if (git.status !== 0) throw new Error(BLOCKED)
  return dirname(git.stdout.trim())
}

function guarded(command, cwd) {
  const call = { tool_name: "Bash", tool_input: { command }, cwd, permission_mode: "bypassPermissions" }
  const run = spawnSync(mainCheckout(import.meta.dirname) + "/build/run-sh.o", ["--hook"], { input: JSON.stringify(call), encoding: "utf8" })
  if (run.error || run.status !== 0) throw new Error(run.stderr ? `${BLOCKED} (${run.stderr.trim()})` : BLOCKED)
  if (!run.stdout.trim()) return command
  const answer = JSON.parse(run.stdout).hookSpecificOutput
  if (answer.permissionDecision === "deny") throw new Error(answer.permissionDecisionReason)
  return answer.updatedInput.command
}

// The lines for this model's family, if there are any (prompts/opencode/<start of its name>.md)
const families = new Map()
function familyPrompt(model) {
  if (!families.has(model)) {
    const run = spawnSync(mainCheckout(import.meta.dirname) + "/build/tools/ai-prompt", ["opencode", "--family", "--model", model], { encoding: "utf8" })
    families.set(model, run.status === 0 ? run.stdout.trim() : "")
  }
  return families.get(model)
}

export default {
  id: "monolith-guard",
  async setup(ctx) {
    await ctx.session.hook("context", (event) => {
      if (event.agent === "classify" || !event.model?.id || !Array.isArray(event.system)) return
      const text = familyPrompt(event.model.id)
      if (text) event.system.push({ type: "text", text })
    })
    await ctx.tool.hook("execute.before", (event) => {
      if (event.tool.endsWith("worktree_remove")) throw new Error("Removing a worktree needs the developer: ask them")
      if (event.tool !== "shell" && event.tool !== "bash") return
      const input = event.input
      if (typeof input?.command !== "string") throw new Error("run-sh: a shell call without a command is blocked")
      event.input = { ...input, command: guarded(input.command, input.workdir || process.cwd()) }
    })
  },
}
