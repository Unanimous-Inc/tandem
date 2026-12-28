#!/usr/bin/env node
// The Zed project tasks: .zed/tasks.json checked against the tree.
//
// Zed reads .zed/tasks.json as an array of TaskTemplate objects and denies
// unknown fields (crates/task/src/task_template.rs, v1.33.0). This check keeps
// the file honest: every task has a label and a command, the fields and enum
// values are ones Zed accepts, every $ZED_* variable is one Zed sets, every
// `make` target exists in the Makefile, every `bin/tandem` subcommand exists in
// the compiler's help, the current-file tasks read $ZED_FILE and save the
// buffer first, the build/run/test tasks are present, the run task carries the
// `tandem-run` tag the zed-tandem gutter run button uses, and every task label
// is documented in docs/zed.md. The JSON task example in docs/zed.md is checked
// by the same rules, so the copy-paste path cannot drift from the real file.
// docs/zed.md must also name the extension's features and settings, and
// README.md must name the run button and its tag.
//
// Usage: node tests/zed-tasks.mjs [root]

import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(process.argv[2] ?? path.join(here, ".."));

const errors = [];
const fail = (message) => errors.push(message);

const ALLOWED_FIELDS = new Set([
  "label",
  "command",
  "args",
  "env",
  "cwd",
  "use_new_terminal",
  "allow_concurrent_runs",
  "reveal",
  "reveal_target",
  "hide",
  "tags",
  "shell",
  "show_summary",
  "show_command",
  "save",
  "hooks",
]);
const REVEAL = new Set(["always", "no_focus", "never"]);
const REVEAL_TARGET = new Set(["dock", "center"]);
const HIDE = new Set(["never", "always", "on_success"]);
const SAVE = new Set(["all", "current", "none"]);
const HOOKS = new Set(["create_worktree"]);
const ZED_VARIABLES = new Set([
  "ZED_FILE",
  "ZED_FILENAME",
  "ZED_DIRNAME",
  "ZED_STEM",
  "ZED_RELATIVE_FILE",
  "ZED_RELATIVE_DIR",
  "ZED_WORKTREE_ROOT",
  "ZED_SYMBOL",
  "ZED_SELECTED_TEXT",
  "ZED_LANGUAGE",
  "ZED_ROW",
  "ZED_COLUMN",
  "ZED_MAIN_GIT_WORKTREE",
  "ZED_GIT_SHA",
  "ZED_GIT_SHA_SHORT",
  "ZED_GIT_REPOSITORY_NAME",
  "ZED_GIT_REPOSITORY_PATH",
  "ZED_GIT_REF",
]);
const FILE_SUBCOMMANDS = ["run", "build", "check", "fmt", "lint"];

function readJson(file, what) {
  try {
    return JSON.parse(readFileSync(file, "utf8"));
  } catch (error) {
    fail(`${what} is not valid JSON: ${error.message}`);
    return null;
  }
}

function makefileTargets() {
  const text = readFileSync(path.join(root, "Makefile"), "utf8");
  const targets = new Set();
  for (const line of text.split("\n")) {
    const match = line.match(/^([A-Za-z0-9_.-]+):/);
    if (match) targets.add(match[1]);
  }
  return targets;
}

function tandemSubcommands() {
  const binary = path.join(root, "bin/tandem");
  const result = spawnSync(binary, ["--help"], { encoding: "utf8" });
  if (result.error) {
    fail(`cannot run ${binary} --help: ${result.error.message}`);
    return new Set();
  }
  const help = result.stdout ?? "";
  const commands = new Set();
  let inCommands = false;
  for (const line of help.split("\n")) {
    if (line.trim() === "Commands") {
      inCommands = true;
      continue;
    }
    if (!inCommands) continue;
    if (line.trim() === "" || line.trim() === "Options") break;
    const match = line.match(/^\s{2}([a-z]+)\s/);
    if (match) commands.add(match[1]);
  }
  if (commands.size === 0) fail("bin/tandem --help listed no commands");
  return commands;
}

function variablesIn(text) {
  const found = [];
  for (const match of text.matchAll(/\$\{?(ZED_[A-Z0-9_]+)/g)) {
    found.push(match[1]);
  }
  return found;
}

function checkVariables(where, text) {
  for (const name of variablesIn(text)) {
    if (name.startsWith("ZED_CUSTOM_")) continue;
    if (!ZED_VARIABLES.has(name)) {
      fail(`${where} uses $${name}, which is not a Zed task variable`);
    }
  }
}

function validateTasks(tasks, where, { makeTargets, subcommands, allowMake }) {
  if (!Array.isArray(tasks) || tasks.length === 0) {
    fail(`${where} must be a non-empty array of tasks`);
    return [];
  }
  const labels = new Set();
  for (const [index, task] of tasks.entries()) {
    const at = `${where}[${index}]`;
    if (task === null || typeof task !== "object" || Array.isArray(task)) {
      fail(`${at} is not an object`);
      continue;
    }
    for (const key of Object.keys(task)) {
      if (!ALLOWED_FIELDS.has(key)) {
        fail(`${at} has field ${JSON.stringify(key)}, which Zed does not accept`);
      }
    }
    const label = task.label;
    if (typeof label !== "string" || label.trim() === "") {
      fail(`${at} has no label`);
    } else {
      if (labels.has(label)) fail(`${where} repeats the label ${JSON.stringify(label)}`);
      labels.add(label);
      checkVariables(`${where} ${JSON.stringify(label)}`, label);
    }
    const name = label ?? at;
    if (typeof task.command !== "string" || task.command.trim() === "") {
      fail(`${where} ${JSON.stringify(name)} has no command`);
      continue;
    }
    checkVariables(`${where} ${JSON.stringify(name)}`, task.command);
    if (task.args !== undefined) {
      if (!Array.isArray(task.args) || task.args.some((arg) => typeof arg !== "string")) {
        fail(`${where} ${JSON.stringify(name)} args must be a list of strings`);
      } else {
        for (const arg of task.args) checkVariables(`${where} ${JSON.stringify(name)}`, arg);
      }
    }
    if (task.env !== undefined) {
      if (task.env === null || typeof task.env !== "object" || Array.isArray(task.env)) {
        fail(`${where} ${JSON.stringify(name)} env must be an object`);
      } else {
        for (const [key, value] of Object.entries(task.env)) {
          if (typeof value !== "string") {
            fail(`${where} ${JSON.stringify(name)} env.${key} must be a string`);
          } else {
            checkVariables(`${where} ${JSON.stringify(name)}`, value);
          }
        }
      }
    }
    if (task.cwd !== undefined) {
      if (typeof task.cwd !== "string") {
        fail(`${where} ${JSON.stringify(name)} cwd must be a string`);
      } else {
        checkVariables(`${where} ${JSON.stringify(name)}`, task.cwd);
      }
    }
    for (const field of [
      "use_new_terminal",
      "allow_concurrent_runs",
      "show_summary",
      "show_command",
    ]) {
      if (task[field] !== undefined && typeof task[field] !== "boolean") {
        fail(`${where} ${JSON.stringify(name)} ${field} must be a boolean`);
      }
    }
    if (task.reveal !== undefined && !REVEAL.has(task.reveal)) {
      fail(`${where} ${JSON.stringify(name)} reveal must be one of ${[...REVEAL].join(", ")}`);
    }
    if (task.reveal_target !== undefined && !REVEAL_TARGET.has(task.reveal_target)) {
      fail(
        `${where} ${JSON.stringify(name)} reveal_target must be one of ${[...REVEAL_TARGET].join(", ")}`,
      );
    }
    if (task.hide !== undefined && !HIDE.has(task.hide)) {
      fail(`${where} ${JSON.stringify(name)} hide must be one of ${[...HIDE].join(", ")}`);
    }
    if (task.save !== undefined && !SAVE.has(task.save)) {
      fail(`${where} ${JSON.stringify(name)} save must be one of ${[...SAVE].join(", ")}`);
    }
    if (task.tags !== undefined) {
      if (!Array.isArray(task.tags) || task.tags.some((tag) => typeof tag !== "string")) {
        fail(`${where} ${JSON.stringify(name)} tags must be a list of strings`);
      }
    }
    if (task.hooks !== undefined) {
      if (!Array.isArray(task.hooks) || task.hooks.some((hook) => !HOOKS.has(hook))) {
        fail(`${where} ${JSON.stringify(name)} hooks must be a list of ${[...HOOKS].join(", ")}`);
      }
    }
    if (task.shell !== undefined) {
      const shell = task.shell;
      const valid =
        shell === "system" ||
        (shell !== null &&
          typeof shell === "object" &&
          !Array.isArray(shell) &&
          ((typeof shell.program === "string" && Object.keys(shell).length === 1) ||
            (shell.with_arguments !== null &&
              typeof shell.with_arguments === "object" &&
              typeof shell.with_arguments.program === "string" &&
              Array.isArray(shell.with_arguments.args) &&
              shell.with_arguments.args.every((arg) => typeof arg === "string") &&
              Object.keys(shell).length === 1)));
      if (!valid) fail(`${where} ${JSON.stringify(name)} shell is not a shape Zed accepts`);
    }

    const args = Array.isArray(task.args) ? task.args : [];
    const joined = [task.command, ...args].join(" ");
    if (variablesIn(joined).includes("ZED_FILE")) {
      if (task.save !== "current" && task.save !== "all") {
        fail(
          `${where} ${JSON.stringify(name)} reads $ZED_FILE but does not save the buffer first (save: "current")`,
        );
      }
    }
    if (task.command === "make") {
      if (!allowMake) {
        fail(`${where} ${JSON.stringify(name)} runs make, which is not a project task here`);
      } else {
        const target = args[0] ?? "all";
        if (!makeTargets.has(target)) {
          fail(`${where} ${JSON.stringify(name)} runs make ${target}, which the Makefile has no target for`);
        }
      }
    } else if (task.command === "bin/tandem" || task.command === "tandem") {
      const subcommand = args[0];
      if (!subcommand) {
        fail(`${where} ${JSON.stringify(name)} runs ${task.command} with no subcommand`);
      } else if (!subcommands.has(subcommand)) {
        fail(
          `${where} ${JSON.stringify(name)} runs ${task.command} ${subcommand}, which the compiler does not list`,
        );
      }
    } else {
      fail(`${where} ${JSON.stringify(name)} has an unexpected command ${JSON.stringify(task.command)}`);
    }
  }
  return tasks;
}

const makeTargets = makefileTargets();
const subcommands = tandemSubcommands();

const tasksFile = path.join(root, ".zed/tasks.json");
const tasks = readJson(tasksFile, ".zed/tasks.json");
const validated = tasks === null ? [] : validateTasks(tasks, ".zed/tasks.json", { makeTargets, subcommands, allowMake: true });

const labels = validated.map((task) => task.label).filter((label) => typeof label === "string");
const bySubcommand = (subcommand) =>
  validated.some(
    (task) =>
      task.command === "bin/tandem" &&
      Array.isArray(task.args) &&
      task.args[0] === subcommand &&
      task.args.some((arg) => arg.includes("$ZED_FILE")),
  );
if (!validated.some((task) => task.command === "make" && (task.args ?? []).length === 0)) {
  fail(".zed/tasks.json has no task that builds the compiler (make)");
}
for (const subcommand of FILE_SUBCOMMANDS) {
  if (!bySubcommand(subcommand)) {
    fail(`.zed/tasks.json has no bin/tandem ${subcommand} task for the current file`);
  }
}
const runTask = validated.find(
  (task) =>
    task.command === "bin/tandem" &&
    Array.isArray(task.args) &&
    task.args[0] === "run" &&
    task.args.some((arg) => arg.includes("$ZED_FILE")),
);
if (!runTask || !Array.isArray(runTask.tags) || !runTask.tags.includes("tandem-run")) {
  fail(".zed/tasks.json run task does not carry the tandem-run tag for the gutter run button");
}
if (
  !validated.some(
    (task) =>
      (task.command === "bin/tandem" && Array.isArray(task.args) && task.args[0] === "test") ||
      (task.command === "make" && Array.isArray(task.args) && task.args[0] === "test"),
  )
) {
  fail(".zed/tasks.json has no test task");
}

const docsFile = path.join(root, "docs/zed.md");
let docs = "";
try {
  docs = readFileSync(docsFile, "utf8");
} catch (error) {
  fail(`docs/zed.md cannot be read: ${error.message}`);
}
for (const label of labels) {
  if (!docs.includes(label)) {
    fail(`docs/zed.md does not document the task ${JSON.stringify(label)}`);
  }
}
for (const needle of ["tandem-run", "run button", "fn main"]) {
  if (!docs.includes(needle)) {
    fail(`docs/zed.md does not describe the gutter run button (${needle})`);
  }
}
for (const needle of [
  "lsp.tdm-lsp",
  "TANDEM_LSP",
  "TANDEM_BIN",
  "format_on_save",
  "Highlighting",
  "Quick fixes",
  "Hover and definition",
  "Document symbols",
  "Signature help and inlay hints",
  "Completion",
  "Document links",
  "29 snippets",
]) {
  if (!docs.includes(needle)) {
    fail(`docs/zed.md does not mention ${needle}`);
  }
}

const readme = readFileSync(path.join(root, "README.md"), "utf8");
for (const needle of [".zed/tasks.json", "docs/zed.md", "tandem-run", "run button", "fn main"]) {
  if (!readme.includes(needle)) fail(`README.md does not mention ${needle}`);
}

let docsTasks = 0;
for (const match of docs.matchAll(/```json\n([\s\S]*?)```/g)) {
  let parsed;
  try {
    parsed = JSON.parse(match[1]);
  } catch (error) {
    fail(`docs/zed.md has a json block that does not parse: ${error.message}`);
    continue;
  }
  if (!Array.isArray(parsed)) continue;
  docsTasks += parsed.length;
  const example = validateTasks(parsed, "docs/zed.md", {
    makeTargets,
    subcommands,
    allowMake: false,
  });
  for (const subcommand of FILE_SUBCOMMANDS) {
    const found = example.some(
      (task) =>
        task.command === "tandem" &&
        Array.isArray(task.args) &&
        task.args[0] === subcommand &&
        task.args.some((arg) => arg.includes("$ZED_FILE")),
    );
    if (!found) {
      fail(`docs/zed.md task example has no tandem ${subcommand} task for the current file`);
    }
  }
  const exampleRun = example.find(
    (task) =>
      task.command === "tandem" &&
      Array.isArray(task.args) &&
      task.args[0] === "run" &&
      task.args.some((arg) => arg.includes("$ZED_FILE")),
  );
  if (!exampleRun || !Array.isArray(exampleRun.tags) || !exampleRun.tags.includes("tandem-run")) {
    fail("docs/zed.md task example run task does not carry the tandem-run tag");
  }
}
if (docsTasks === 0) fail("docs/zed.md has no JSON task example");

if (errors.length > 0) {
  for (const error of errors) console.log(`FAIL  zed-tasks: ${error}`);
  process.exit(1);
}
console.log(
  `ok    zed-tasks: ${validated.length} project tasks, ${docsTasks} documented tasks, every make target and tandem subcommand exists`,
);
