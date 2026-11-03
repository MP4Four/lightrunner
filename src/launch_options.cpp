#include "model.hpp"
#include <shlwapi.h>

namespace ll {
std::wstring hotkeyText(int key, int modifiers) {
  if (!key)
    return L"快捷键未生效";
  std::wstring text;
  if (modifiers & MOD_CONTROL)
    text += L"Ctrl + ";
  if (modifiers & MOD_ALT)
    text += L"Alt + ";
  if (modifiers & MOD_SHIFT)
    text += L"Shift + ";
  if (modifiers & MOD_WIN)
    text += L"Win + ";
  if (key == VK_SPACE)
    text += L"Space";
  else if (key >= VK_F1 && key <= VK_F24)
    text += L"F" + std::to_wstring(key - VK_F1 + 1);
  else
    text += wchar_t(key);
  return text;
}
std::wstring absoluteTarget(std::wstring value, const std::filesystem::path &base) {
  if (value.empty() || PathIsURLW(value.c_str()))
    return value;
  value = expandPath(value, base);
  std::filesystem::path path(value);
  if (path.is_absolute())
    return path.lexically_normal().wstring();
  // Preserve PATH-resolved command names such as notepad.exe.
  auto ext = lower(path.extension().wstring());
  if (value.find_first_of(L"\\/") == value.npos && (ext == L".exe" || ext == L".com"))
    return value;
  if (value.find_first_of(L"\\/") != value.npos || path.has_extension())
    return (base / path).lexically_normal().wstring();
  return value;
}
bool scriptTarget(const std::wstring &target) {
  if (PathIsURLW(target.c_str()))
    return false;
  auto ext = lower(std::filesystem::path(target).extension().wstring());
  return ext == L".py" || ext == L".pyw" || ext == L".jar";
}
static std::wstring psLiteral(const std::wstring &value) {
  std::wstring result = L"'";
  for (auto ch : value) {
    result += ch;
    if (ch == L'\'')
      result += ch;
  }
  return result + L"'";
}
std::wstring terminalScript(const std::wstring &target, const std::wstring &arguments,
                            const std::wstring &directory, const std::wstring &shell) {
  auto ext = lower(std::filesystem::path(target).extension().wstring());
  std::wstring executable = target, args = arguments;
  if (ext == L".py" || ext == L".pyw") {
    executable = L"python.exe";
    args = quoteArg(target) + L" " + arguments;
  } else if (ext == L".jar") {
    executable = L"java.exe";
    args = L"-jar " + quoteArg(target) + L" " + arguments;
  } else if (ext == L".ps1") {
    executable = shell;
    args = L"-NoLogo -NoProfile -File " + quoteArg(target) + L" " + arguments;
  }
  // Arguments go directly to CreateProcess through ProcessStartInfo, never to a shell parser.
  return L"$ErrorActionPreference='Stop'; try { Set-Location -LiteralPath " + psLiteral(directory) +
         L"; $p=New-Object System.Diagnostics.ProcessStartInfo; "
         L"$p.UseShellExecute=$false; $p.FileName=" +
         psLiteral(executable) + L"; $p.Arguments=" + psLiteral(args) + L"; $p.WorkingDirectory=" +
         psLiteral(directory) + L"; Write-Host " + psLiteral(executable + L" " + args) +
         L"; $c=[System.Diagnostics.Process]::Start($p); $c.WaitForExit(); "
         L"Write-Host ('Exit code: '+$c.ExitCode) } catch { Write-Host $_ -ForegroundColor Red }";
}
std::wstring commandScript(const std::wstring &target, const std::wstring &command,
                           const std::wstring &directory) {
  std::wstring expanded;
  for (size_t n = 0; n < command.size();) {
    size_t length = 0;
    for (auto token : {L"\"%FILE%\"", L"'%FILE%'", L"%FILE%", L"$FILE%"}) {
      size_t size = wcslen(token);
      if (command.compare(n, size, token) == 0) {
        length = size;
        break;
      }
    }
    if (length) {
      expanded += psLiteral(target);
      n += length;
    } else
      expanded += command[n++];
  }
  // The user's command is intentionally Shell syntax. Only the file substitution is quoted.
  return L"Set-Location -LiteralPath " + psLiteral(directory) + L";\n" + expanded;
}
std::wstring terminalArguments(const std::wstring &format, const std::wstring &shell,
                               const std::wstring &shellArgs) {
  std::wstring result;
  for (size_t n = 0; n < format.size();) {
    if (format.compare(n, 7, L"%SHELL%") == 0) {
      result += quoteArg(shell);
      n += 7;
    } else if (format.compare(n, 12, L"%SHELL_ARGS%") == 0) {
      result += shellArgs;
      n += 12;
    } else
      result += format[n++];
  }
  return result;
}
std::wstring encodePowerShell(const std::wstring &script) {
  static constexpr wchar_t alphabet[] =
      L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  auto bytes = reinterpret_cast<const unsigned char *>(script.data());
  size_t size = script.size() * sizeof(wchar_t);
  std::wstring result;
  for (size_t i = 0; i < size; i += 3) {
    unsigned v = unsigned(bytes[i]) << 16;
    if (i + 1 < size)
      v |= unsigned(bytes[i + 1]) << 8;
    if (i + 2 < size)
      v |= bytes[i + 2];
    result += alphabet[(v >> 18) & 63];
    result += alphabet[(v >> 12) & 63];
    result += i + 1 < size ? alphabet[(v >> 6) & 63] : L'=';
    result += i + 2 < size ? alphabet[v & 63] : L'=';
  }
  return result;
}
} // namespace ll
