#!/usr/bin/env python3
"""Lets kati (a GNU make clone) run as `make` inside the app. ios_system runs every command on a new thread of the
same process, so kati's global state is made thread-local: each run, including a nested $(MAKE), starts fresh.
Commands run in dash through ios_system instead of posix_spawn, and kati installs no SIGSEGV handler."""
import pathlib, re, sys

src = pathlib.Path(sys.argv[1]) / "src"

def edit(name, old, new, count=1):
    file = src / name
    text = file.read_text()
    if new and new in text:
        return
    if text.count(old) != count:
        sys.exit(f"{name}: expected {count} match(es) for {old[:70]!r}")
    file.write_text(text.replace(old, new))

# Global and static state, by file: (text as written, text with thread_local).
state = {
    "flags.h": ["extern Flags g_flags;"],
    "flags.cc": ["Flags g_flags;"],
    "symtab.h": ["extern std::vector<std::string*>* g_symbols;", "extern Symbol kEmptySym;", "extern Symbol kShellSym;",
                 "extern Symbol kAllowRulesSym;", "extern Symbol kKatiReadonlySym;"],
    "symtab.cc": ["std::vector<std::string*>* g_symbols;", "static std::vector<SymbolData> g_symbol_data;",
                  "Symbol kEmptySym;", "Symbol kShellSym;", "Symbol kAllowRulesSym;", "Symbol kKatiReadonlySym;",
                  "Symbol kVariablesSym;", "Symbol kKatiSymbolsSym;", "static Symtab g_symtab;"],
    "log.h": ["extern bool g_log_no_exit;", "extern std::string* g_last_error;"],
    "log.cc": ["bool g_log_no_exit;", "std::string* g_last_error;"],
    "eval.h": ["  static SymbolSet used_undefined_vars_;"],
    "eval.cc": ["SymbolSet Evaluator::used_undefined_vars_;"],
    "var.h": ["  static std::unordered_map<const Var*, std::string> diagnostic_messages_;", "  static bool is_set_;",
              "  static int shell_status_;", "  static std::string shell_status_string_;", "  static SymbolSet used_env_vars_;"],
    "var.cc": ["std::unordered_map<const Var*, std::string> Var::diagnostic_messages_;", "bool ShellStatusVar::is_set_ = false;",
               "int ShellStatusVar::shell_status_ = 0;", "std::string ShellStatusVar::shell_status_string_;",
               "  static Var* undefined_var;", "SymbolSet Vars::used_env_vars_;"],
    "dep.cc": ["static std::vector<std::unique_ptr<DepNode>> g_dep_node_pool;"],
    "fileutil.cc": ["static GlobCache g_gc;"],
    "find.cc": ["static unsigned int find_emulator_node_cnt = 0;", "static FindEmulator* g_instance;"],
    "func.cc": ["static std::vector<CommandResult*> g_command_results;"],
    "parser.cc": ["  static std::vector<ParseErrorStmt*> parse_errors;", "std::vector<ParseErrorStmt*> Parser::parse_errors;"],
    "stats.cc": ["std::vector<Stats*>* g_stats;"],
    "file_cache.cc": ["  static MakefileCacheManager instance;"],
    "main.cc": ["  static SegfaultHandler* global_handler;", "SegfaultHandler* SegfaultHandler::global_handler = nullptr;"],
}
for name, declarations in state.items():
    for declaration in declarations:
        stripped = declaration.lstrip()
        indent = declaration[: len(declaration) - len(stripped)]
        if stripped.startswith("extern "):
            local = indent + "extern thread_local " + stripped[len("extern "):]
        elif stripped.startswith("static "):
            local = indent + "static thread_local " + stripped[len("static "):]
        else:
            local = indent + "thread_local " + stripped
        file = src / name
        text = file.read_text()
        if local in text:
            continue
        if not re.search(r"^" + re.escape(declaration) + r"$", text, re.M):
            sys.exit(f"{name}: no line {declaration!r}")
        file.write_text(re.sub(r"^" + re.escape(declaration) + r"$", lambda _: local, text, count=1, flags=re.M))

# No process-wide crash handler inside an app.
edit("main.cc", "  sigaction(SIGSEGV, &new_action_, &orig_action_);\n", "")
edit("main.cc", "  sigaction(SIGSEGV, &orig_action_, nullptr);\n", "")
# The app's folder tells makefile from Makefile (upstream assumes Apple file systems do not).
edit("main.cc", '    g_flags.makefile = "GNUmakefile";\n#if !defined(__APPLE__)\n  } else if (Exists("makefile")) {\n'
     '    g_flags.makefile = "makefile";\n#endif\n',
     '    g_flags.makefile = "GNUmakefile";\n  } else if (Exists("makefile")) {\n    g_flags.makefile = "makefile";\n')

# Commands (recipes and $(shell)): one ios_system command in dash, its output collected in a temporary file.
fileutil = src / "fileutil.cc"
text = fileutil.read_text()
start = text.index("int RunCommand(const std::string& shell,")
end = text.index("  return status;\n}\n", start) + len("  return status;\n}\n")
replacement = r'''extern "C" int operator_run_shell(const char* command, FILE* input, FILE* output, FILE* errors);

// In the app (iOS) commands are ios_system commands of the same process: /bin/sh is dash (command/command.c), and
// the output is collected in a temporary file.
int RunCommand(const std::string& shell,
               const std::string& shellflag,
               const std::string& cmd,
               RedirectStderr redirect_stderr,
               std::string* s) {
  FILE* output = tmpfile();
  if (!output)
    PERROR("tmpfile failed");
  FILE* errors = thread_stderr;
  if (redirect_stderr == RedirectStderr::STDOUT)
    errors = output;
  else if (redirect_stderr == RedirectStderr::DEV_NULL)
    errors = fopen("/dev/null", "w");
  int code = operator_run_shell(cmd.c_str(), thread_stdin, output, errors);
  if (errors != output && errors != thread_stderr && errors)
    fclose(errors);
  rewind(output);
  char buffer[4096];
  size_t length;
  while ((length = fread(buffer, 1, sizeof(buffer), output)) > 0)
    s->append(buffer, length);
  fclose(output);
  return (code & 0xff) << 8;
}
'''
fileutil.write_text(text[:start] + replacement + text[end:])

# --- GNU make features FFmpeg's Makefiles use, which kati lacked ---

# vpath PATTERN DIRECTORIES: the directories (expanded now, as GNU make does) go in a variable of their own, named with
# the pattern in .KATI_VPATH; the dependency builder looks there, and in VPATH, for a prerequisite that has no rule and
# is not where it is named, and uses the path it found ($<, $^ and the existence check). `vpath` alone and
# `vpath PATTERN` (clearing) are accepted and do nothing.
edit("parser.cc", "  void ParseUnexport(std::string_view line, std::string_view) {",
     """  void ParseVpath(std::string_view line, std::string_view) {
    std::string_view rest = TrimSpace(line);
    size_t space = rest.find_first_of(" \\t");
    if (space == std::string_view::npos)
      return;
    std::string_view pattern = rest.substr(0, space);
    std::string_view dirs = TrimLeftSpace(rest.substr(space));
    static thread_local int count = 0;
    std::string name = ".KATI_VPATH_" + std::to_string(++count);
    Loc mutable_loc(loc_);
    AssignStmt* dir_stmt = new AssignStmt();
    dir_stmt->set_loc(loc_);
    dir_stmt->lhs = Value::NewLiteral(Intern(name).str());
    dir_stmt->rhs = ParseExpr(&mutable_loc, dirs);
    dir_stmt->orig_rhs = dirs;
    dir_stmt->op = AssignOp::COLON_EQ;
    dir_stmt->directive = AssignDirective::NONE;
    out_stmts_->push_back(dir_stmt);
    std::string_view entry = Intern(std::string(pattern) + "=" + name).str();
    AssignStmt* list_stmt = new AssignStmt();
    list_stmt->set_loc(loc_);
    list_stmt->lhs = Value::NewLiteral(Intern(".KATI_VPATH").str());
    list_stmt->rhs = ParseExpr(&mutable_loc, entry);
    list_stmt->orig_rhs = entry;
    list_stmt->op = AssignOp::PLUS_EQ;
    list_stmt->directive = AssignDirective::NONE;
    out_stmts_->push_back(list_stmt);
    after_rule_ = false;
  }

  void ParseUnexport(std::string_view line, std::string_view) {""")
edit("parser.cc", '    {"unexport", &Parser::ParseUnexport}};',
     '    {"unexport", &Parser::ParseUnexport}, {"vpath", &Parser::ParseVpath}};')
edit("dep.cc", """  bool Exists(Symbol target) {
    return (rules_.find(target) != rules_.end()) || phony_.exists(target) ||
           ::Exists(target.str());
  }""", """  bool Exists(Symbol target) {
    return (rules_.find(target) != rules_.end()) || phony_.exists(target) ||
           ::Exists(target.str()) || !(VpathResolve(target) == target);
  }

  // Where vpath and VPATH find a prerequisite that has no rule and is not where it is named (itself otherwise).
  Symbol VpathResolve(Symbol name) {
    std::string_view s = name.str();
    if (s.empty() || s[0] == '/' || rules_.find(name) != rules_.end() || phony_.exists(name) || ::Exists(s))
      return name;
    if (!vpath_loaded_) {
      vpath_loaded_ = true;
      std::string list = ev_->LookupVar(Intern(".KATI_VPATH"))->Eval(ev_);
      for (std::string_view entry : WordScanner(list)) {
        size_t equals = entry.find('=');
        if (equals == std::string_view::npos)
          continue;
        std::string dirs = ev_->LookupVar(Intern(entry.substr(equals + 1)))->Eval(ev_);
        vpaths_.push_back({std::string(entry.substr(0, equals)), dirs});
      }
      std::string all = ev_->LookupVar(Intern("VPATH"))->Eval(ev_);
      if (!TrimSpace(all).empty())
        vpaths_.push_back({"%", all});
    }
    for (const auto& vpath : vpaths_) {
      if (!Pattern(vpath.first).Match(s))
        continue;
      std::string dirs = vpath.second;
      for (char& c : dirs)
        if (c == ':')
          c = ' ';
      for (std::string_view dir : WordScanner(dirs)) {
        while (dir.size() > 1 && dir.back() == '/')
          dir.remove_suffix(1);
        std::string candidate = dir == "." ? std::string(s) : std::string(dir) + "/" + std::string(s);
        if (::Exists(candidate))
          return Intern(candidate);
      }
    }
    return name;
  }

  bool vpath_loaded_ = false;
  std::vector<std::pair<std::string, std::string>> vpaths_;""")
edit("dep.cc", """  DepNode* BuildPlan(Symbol output, Symbol needed_by UNUSED) {
    LOG("BuildPlan: %s for %s", output.c_str(), needed_by.c_str());

    auto found = done_.find(output);
    if (found != done_.end()) {
      return found->second;
    }
""", """  DepNode* BuildPlan(Symbol output, Symbol needed_by UNUSED) {
    LOG("BuildPlan: %s for %s", output.c_str(), needed_by.c_str());

    auto found = done_.find(output);
    if (found != done_.end()) {
      return found->second;
    }
    // A prerequisite found through vpath is built (checked) where it is.
    Symbol named = output;
    output = VpathResolve(output);
    if (!(output == named)) {
      auto at = done_.find(output);
      if (at != done_.end()) {
        done_[named] = at->second;
        return at->second;
      }
    }
""")
edit("dep.cc", """    done_[output] = n;

    const RuleMerger* rule_merger = nullptr;""", """    done_[output] = n;
    done_[named] = n;

    const RuleMerger* rule_merger = nullptr;""")
edit("dep.cc", """    if (rule_merger)
      rule_merger->FillDepNode(output, pattern_rule.get(), n);
    else
      RuleMerger().FillDepNode(output, pattern_rule.get(), n);
""", """    if (rule_merger)
      rule_merger->FillDepNode(output, pattern_rule.get(), n);
    else
      RuleMerger().FillDepNode(output, pattern_rule.get(), n);
    // $<, $^ and the plan name prerequisites where vpath found them.
    for (Symbol& input : n->actual_inputs)
      input = VpathResolve(input);
    for (Symbol& input : n->actual_order_only_inputs)
      input = VpathResolve(input);
""")

# A target-specific assignment may name normal targets and patterns together, as GNU make allows
# (`$(OBJS) $(SUBDIR)%.h.o: CPPFLAGS += ...`); only a rule mixing them is an error.
edit("eval.cc", """  // Check consistency: either all outputs are patterns or none.
  if (pattern_rule_count && (pattern_rule_count != targets->size())) {
    ERROR_LOC(loc, "*** mixed implicit and normal rules: deprecated syntax");
  }
  *is_pattern_rule = pattern_rule_count;""", """  *is_pattern_rule = pattern_rule_count && (pattern_rule_count == targets->size());
  *is_mixed_rule = pattern_rule_count && (pattern_rule_count != targets->size());""")
edit("eval.cc", """                                         std::vector<Symbol>* targets,
                                         bool* is_pattern_rule) {""", """                                         std::vector<Symbol>* targets,
                                         bool* is_pattern_rule,
                                         bool* is_mixed_rule) {""")
edit("eval.cc", """  bool is_pattern_rule;
  std::string_view after_targets =
      ParseRuleTargets(loc_, before_term, &targets, &is_pattern_rule);""", """  bool is_pattern_rule;
  bool is_mixed_rule;
  std::string_view after_targets =
      ParseRuleTargets(loc_, before_term, &targets, &is_pattern_rule, &is_mixed_rule);""")
edit("eval.cc", """  if (!separator_pos) {
    // We used to make this a warning and otherwise accept it, but Make 4.1
    // calls this out as an error, so let's follow.
    Error("*** empty variable name.");
  }
""", """  if (!separator_pos) {
    // We used to make this a warning and otherwise accept it, but Make 4.1
    // calls this out as an error, so let's follow.
    Error("*** empty variable name.");
  }
  if (is_mixed_rule)
    ERROR_LOC(loc_, "*** mixed implicit and normal rules: deprecated syntax");
""")

# GNU make's built-in variables that Makefiles use without defining (FFmpeg's `$(RM) $@` ran `libavfilter.a` as a
# command).
edit("main.cc", '       "AR?=ar\\n"\n', '       "AR?=ar\\n"\n       "ARFLAGS?=rv\\n"\n       "AS?=as\\n"\n       "CPP?=$(CC) -E\\n"\n       "LD?=ld\\n"\n       "RM?=rm -f\\n"\n')
