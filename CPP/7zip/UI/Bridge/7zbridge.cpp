// bridge/7zbridge.cpp

#include "StdAfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#include "../../../Common/MyWindows.h"
#include "../../../Common/MyInitGuid.h"
#include "../../../Common/Defs.h"
#include "../../../Common/IntToString.h"
#include "../../../Common/StringConvert.h"
#include "../../../Common/CommandLineParser.h"
#include "../../../Common/MyLinux.h"

#include "../../../Windows/DLL.h"
#include "../../../Windows/FileDir.h"
#include "../../../Windows/FileFind.h"
#include "../../../Windows/FileName.h"
#include "../../../Windows/PropVariant.h"

#include "../../Common/FileStreams.h"
#include "../../Archive/IArchive.h"
#include "../../ICoder.h"
#include "../../IPassword.h"
#include "../../PropID.h"
#include "../../../../C/7zCrc.h"

#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef _WIN32
#ifndef SYMBOLIC_LINK_FLAG_DIRECTORY
#define SYMBOLIC_LINK_FLAG_DIRECTORY 0x1
#endif
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
extern "C" __declspec(dllimport) BOOLEAN WINAPI CreateSymbolicLinkW(
    const wchar_t *lpSymlinkFileName, const wchar_t *lpTargetFileName, DWORD dwFlags);
HINSTANCE g_hInstance = NULL;
#endif

#ifdef __clang__
#pragma GCC diagnostic ignored "-Wc++98-compat-pedantic"
#endif

using namespace NWindows;
using namespace NFile;

static void PrintError(const char *message)
{
  fputs(message, stderr);
  fputc('\n', stderr);
}

static std::string ToUtf8(const UString &s)
{
  AString a;
  UnicodeStringToMultiByte2(a, s, CP_UTF8);
  return std::string(a.Ptr(), a.Len());
}

static FString ToFString(const UString &s)
{
  return us2fs(s.Ptr());
}

static UString ToUString(const char *s)
{
  return MultiByteToUnicodeString(AString(s), CP_UTF8);
}

static void JsonString(FILE *out, const std::string &s)
{
  fputc('"', out);
  for (unsigned char c : s)
  {
    switch (c)
    {
      case '"': fputs("\\\"", out); break;
      case '\\': fputs("\\\\", out); break;
      case '\b': fputs("\\b", out); break;
      case '\f': fputs("\\f", out); break;
      case '\n': fputs("\\n", out); break;
      case '\r': fputs("\\r", out); break;
      case '\t': fputs("\\t", out); break;
      default:
        if (c < 0x20)
          fprintf(out, "\\u%04X", (unsigned)c);
        else
          fputc(c, out);
        break;
    }
  }
  fputc('"', out);
}

static void JsonStringOrNull(FILE *out, const std::string &s, bool present)
{
  if (!present)
    fputs("null", out);
  else
    JsonString(out, s);
}

static void WriteUInt(FILE *out, UInt64 value)
{
  fprintf(out, "%llu", (unsigned long long)value);
}

static FILE *OpenOutputFile(const FString &path)
{
#ifdef _WIN32
  FILE *file = NULL;
  if (_wfopen_s(&file, path.Ptr(), L"wb") != 0)
    return NULL;
  return file;
#else
  return fopen(path.Ptr(), "wb");
#endif
}

static const char *OpResultName(Int32 code, std::string &storage)
{
  switch (code)
  {
    case NArchive::NExtract::NOperationResult::kOK: return "ok";
    case NArchive::NExtract::NOperationResult::kUnsupportedMethod: return "unsupported_method";
    case NArchive::NExtract::NOperationResult::kDataError: return "data_error";
    case NArchive::NExtract::NOperationResult::kCRCError: return "crc_error";
    case NArchive::NExtract::NOperationResult::kUnavailable: return "unavailable";
    case NArchive::NExtract::NOperationResult::kUnexpectedEnd: return "unexpected_end";
    case NArchive::NExtract::NOperationResult::kDataAfterEnd: return "data_after_end";
    case NArchive::NExtract::NOperationResult::kIsNotArc: return "is_not_arc";
    case NArchive::NExtract::NOperationResult::kHeadersError: return "headers_error";
    case NArchive::NExtract::NOperationResult::kWrongPassword: return "wrong_password";
    default: break;
  }
  char buf[32];
  ConvertUInt32ToString((UInt32)code, buf);
  storage = "unknown_";
  storage += buf;
  return storage.c_str();
}

static void AddFlagNames(UInt32 flags, std::vector<std::string> &names)
{
  struct FlagEntry { UInt32 bit; const char *name; };
  static const FlagEntry kFlags[] =
  {
    { kpv_ErrorFlags_IsNotArc, "is_not_arc" },
    { kpv_ErrorFlags_HeadersError, "headers_error" },
    { kpv_ErrorFlags_EncryptedHeadersError, "encrypted_headers_error" },
    { kpv_ErrorFlags_UnavailableStart, "unavailable_start" },
    { kpv_ErrorFlags_UnconfirmedStart, "unconfirmed_start" },
    { kpv_ErrorFlags_UnexpectedEnd, "unexpected_end" },
    { kpv_ErrorFlags_DataAfterEnd, "data_after_end" },
    { kpv_ErrorFlags_UnsupportedMethod, "unsupported_method" },
    { kpv_ErrorFlags_UnsupportedFeature, "unsupported_feature" },
    { kpv_ErrorFlags_DataError, "data_error" },
    { kpv_ErrorFlags_CrcError, "crc_error" }
  };
  UInt32 accounted = 0;
  for (const FlagEntry &entry : kFlags)
  {
    if (flags & entry.bit)
    {
      names.push_back(entry.name);
      accounted |= entry.bit;
    }
  }
  UInt32 remaining = flags & ~accounted;
  if (remaining != 0)
  {
    char buf[32];
    ConvertUInt32ToString(remaining, buf);
    std::string name("unknown_");
    name += buf;
    names.push_back(name);
  }
}

// ---------------------------------------------------------------------------
// Output stream with CRC tracking

class CBridgeOutStream Z7_final : public ISequentialOutStream, public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_1(ISequentialOutStream)
public:
  CMyComPtr<IOutStream> File;
  COutFileStream *RawFile;
  UInt64 Written;
  UInt32 Crc;
  bool Failed;

  explicit CBridgeOutStream(COutFileStream *file)
    : File(file), RawFile(file), Written(0), Crc(CRC_INIT_VAL), Failed(false) {}

  UInt64 WrittenSize() const { return Written; }
  UInt32 FinalCrc() const { return CRC_GET_DIGEST(Crc); }
  bool HasFailed() const { return Failed; }
  HRESULT CloseFile()
  {
    if (!RawFile)
      return E_FAIL;
    return RawFile->Close();
  }
};

Z7_COM7F_IMF(CBridgeOutStream::Write(const void *data, UInt32 size, UInt32 *processedSize))
{
  if (processedSize)
    *processedSize = 0;
  if (!File)
  {
    Failed = true;
    return E_FAIL;
  }
  UInt32 processed = 0;
  HRESULT hr = File->Write(data, size, &processed);
  if (processed != 0)
  {
    Written += processed;
    Crc = CrcUpdate(Crc, data, processed);
  }
  if (processedSize)
    *processedSize = processed;
  if (hr != S_OK || processed != size)
  {
    Failed = true;
    if (hr == S_OK)
      hr = E_FAIL;
  }
  return hr;
}

// ---------------------------------------------------------------------------
// Media type and entry records

struct EntryRecord
{
  UInt32 index = 0;
  UString path;
  std::string output;
  bool has_output = false;
  std::string kind = "file";
  bool has_size = false;
  UInt64 declared_size = 0;
  bool has_crc_expected = false;
  UInt32 crc_expected = 0;
  bool has_written = false;
  UInt64 written = 0;
  bool has_crc_actual = false;
  UInt32 crc_actual = 0;
  Int32 op_code = -1;
  std::string op_result = "not_processed";
  bool write_ok = true;
  std::string reason;
  std::string link_target;
  bool has_link_target = false;
  bool symlink_in_data = false;
};

static UString GetEntryString(IInArchive *archive, UInt32 index, PROPID propId, bool &present)
{
  present = false;
  NCOM::CPropVariant prop;
  if (archive->GetProperty(index, propId, &prop) != S_OK)
    return UString();
  if (prop.vt == VT_BSTR && prop.bstrVal)
  {
    present = true;
    UString s;
    s = prop.bstrVal;
    return s;
  }
  return UString();
}

static bool GetEntryBool(IInArchive *archive, UInt32 index, PROPID propId)
{
  NCOM::CPropVariant prop;
  if (archive->GetProperty(index, propId, &prop) != S_OK)
    return false;
  return prop.vt == VT_BOOL && prop.boolVal != VARIANT_FALSE;
}

static bool GetEntryUInt64(IInArchive *archive, UInt32 index, PROPID propId, UInt64 &value)
{
  NCOM::CPropVariant prop;
  if (archive->GetProperty(index, propId, &prop) != S_OK)
    return false;
  switch (prop.vt)
  {
    case VT_UI8: value = (UInt64)prop.uhVal.QuadPart; return true;
    case VT_UI4: value = prop.ulVal; return true;
    case VT_UI2: value = prop.uiVal; return true;
    case VT_UI1: value = prop.bVal; return true;
    default: return false;
  }
}

static bool GetEntryUInt32(IInArchive *archive, UInt32 index, PROPID propId, UInt32 &value)
{
  UInt64 v = 0;
  if (!GetEntryUInt64(archive, index, propId, v) || v > 0xFFFFFFFFu)
    return false;
  value = (UInt32)v;
  return true;
}

static bool GetArchiveUInt32(IInArchive *archive, PROPID propId, UInt32 &value)
{
  NCOM::CPropVariant prop;
  if (archive->GetArchiveProperty(propId, &prop) != S_OK)
    return false;
  if (prop.vt == VT_UI4)
  {
    value = prop.ulVal;
    return true;
  }
  return false;
}

static UString GetArchiveString(IInArchive *archive, PROPID propId, bool &present)
{
  present = false;
  NCOM::CPropVariant prop;
  if (archive->GetArchiveProperty(propId, &prop) != S_OK)
    return UString();
  if (prop.vt == VT_BSTR && prop.bstrVal)
  {
    present = true;
    UString s;
    s = prop.bstrVal;
    return s;
  }
  return UString();
}

// ---------------------------------------------------------------------------
// Path policy

static bool IsAsciiReservedName(const UString &name)
{
  UString base;
  for (unsigned i = 0; i < name.Len(); ++i)
  {
    wchar_t c = name[i];
    if (c == L'.')
      break;
    if (c >= L'a' && c <= L'z')
      c = (wchar_t)(c - L'a' + L'A');
    base += c;
  }
  static const wchar_t *kNames[] = { L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$" };
  for (const wchar_t *reserved : kNames)
    if (base == reserved)
      return true;
  if (base.Len() >= 4 &&
      (base.IsPrefixedBy_Ascii_NoCase("COM") || base.IsPrefixedBy_Ascii_NoCase("LPT")))
  {
    wchar_t digit = base[3];
    if (base.Len() == 4 &&
        ((digit >= L'1' && digit <= L'9') || digit == L'\u00B9' || digit == L'\u00B2' || digit == L'\u00B3'))
      return true;
  }
  return false;
}

static UString SanitizePart(const UString &raw)
{
  if (raw.IsEmpty() || raw == L"." || raw == L"..")
    return UString();
  UString out;
  for (unsigned i = 0; i < raw.Len(); ++i)
  {
    wchar_t c = raw[i];
    if (c == 0)
      c = L'_';
#ifdef _WIN32
    if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"'
        || c == L'|' || c == L'?' || c == L'*' || c == L'/' || c == L'\\')
      c = L'_';
#endif
    out += c;
  }
#ifdef _WIN32
  for (unsigned i = out.Len(); i > 0;)
  {
    wchar_t c = out[i - 1];
    if (c != L'.' && c != L' ')
      break;
    --i;
    out.ReplaceOneCharAtPos(i, L'_');
  }
  if (!out.IsEmpty() && IsAsciiReservedName(out))
    out.InsertAtFront(L'_');
#endif
  return out;
}

struct SafePath
{
  std::vector<UString> parts;
  std::string utf8;
};

static SafePath MakeSafePath(const UString &raw)
{
  SafePath result;
  UString current;
  auto flush = [&]()
  {
    if (!current.IsEmpty())
    {
      UString clean = SanitizePart(current);
      if (!clean.IsEmpty())
        result.parts.push_back(clean);
      current.Empty();
    }
  };
  for (unsigned i = 0; i < raw.Len(); ++i)
  {
    wchar_t c = raw[i];
    if (c == L'/' || c == L'\\')
      flush();
    else
      current += c;
  }
  flush();
  if (result.parts.empty())
    result.parts.push_back(UString(L"_"));
  for (size_t i = 0; i < result.parts.size(); ++i)
  {
    if (i != 0)
      result.utf8 += "/";
    result.utf8 += ToUtf8(result.parts[i]);
  }
  return result;
}

static bool EnsureOutputPath(const FString &outDir,
    const std::vector<UString> &parts, bool wantDir, FString &fullPath, std::string &error)
{
  FString current = outDir;
  for (size_t i = 0; i < parts.size(); ++i)
  {
    if (i != 0)
      current += FCHAR_PATH_SEPARATOR;
    current += ToFString(parts[i]);
    const bool last = (i + 1 == parts.size());
    if (!last || wantDir)
    {
      NFind::CFileInfo info;
      if (info.Find(current))
      {
        if (info.IsOsSymLink() || !info.IsDir())
        {
          error = "output path conflicts with an existing file or link";
          return false;
        }
      }
      else if (!NDir::CreateComplexDir(current))
      {
        error = "could not create output directory";
        return false;
      }
    }
  }
  fullPath = current;
  return true;
}

static bool SymlinkTargetTraversesLink(const FString &fullPath, const UString &target)
{
  const int pos = fullPath.ReverseFind_PathSepar();
  if (pos < 0)
    return false;
  FString current = fullPath;
  current.DeleteFrom((unsigned)(pos + 1));
  UString part;
  bool first = true;
  auto checkPart = [&]() -> bool
  {
    if (part.IsEmpty() || part == L".")
    {
      part.Empty();
      return true;
    }
    if (!first)
      current += FCHAR_PATH_SEPARATOR;
    current += ToFString(part);
    first = false;
    part.Empty();
    NFind::CFileInfo info;
    return !(info.Find(current) && info.IsOsSymLink());
  };
  for (unsigned i = 0; i < target.Len(); ++i)
  {
    const wchar_t c = target[i];
#ifdef _WIN32
    const bool separator = (c == L'/' || c == L'\\');
#else
    const bool separator = (c == L'/');
#endif
    if (separator)
    {
      if (!checkPart())
        return true;
    }
    else
      part += c;
  }
  return !checkPart();
}

static bool SymlinkTargetIsSafe(const UString &target, size_t parentDepth,
    const FString &fullPath)
{
  if (target.IsEmpty())
    return false;
#ifdef _WIN32
  if (target[0] == L'/' || target[0] == L'\\')
    return false;
  if (target.Len() >= 2 && target[1] == L':')
    return false;
#else
  if (target[0] == L'/')
    return false;
#endif
  size_t depth = parentDepth;
  UString part;
  auto flush = [&]() -> bool
  {
    if (part.IsEmpty() || part == L".")
    {
      part.Empty();
      return true;
    }
    if (part == L"..")
    {
      if (depth == 0)
        return false;
      --depth;
    }
    else
    {
      ++depth;
    }
    part.Empty();
    return true;
  };
  for (unsigned i = 0; i < target.Len(); ++i)
  {
    wchar_t c = target[i];
    if (c == 0)
      return false;
#ifdef _WIN32
    const bool separator = (c == L'/' || c == L'\\');
#else
    const bool separator = (c == L'/');
#endif
    if (separator)
    {
      if (!flush())
        return false;
    }
    else
      part += c;
  }
  if (!flush())
    return false;
  return !SymlinkTargetTraversesLink(fullPath, target);
}

static bool RemoveExistingOutput(const FString &fullPath)
{
  NFind::CFileInfo info;
  if (!info.Find(fullPath))
    return true;
  if (info.IsOsSymLink())
    return NDir::DeleteFileAlways(fullPath);
  if (info.IsDir())
    return NDir::RemoveDir(fullPath);
  return NDir::DeleteFileAlways(fullPath);
}

static bool SymlinkTargetIsDirectory(const FString &fullPath, const UString &target)
{
#ifdef _WIN32
  if (target.IsEmpty())
    return false;
  if (target[target.Len() - 1] == L'/' || target[target.Len() - 1] == L'\\')
    return true;
  const int pos = fullPath.ReverseFind_PathSepar();
  if (pos < 0)
    return false;
  FString targetPath = fullPath;
  targetPath.DeleteFrom((unsigned)(pos + 1));
  targetPath += ToFString(target);
  NFind::CFileInfo info;
  return info.Find(targetPath) && info.IsDir();
#else
  (void)fullPath;
  (void)target;
  return false;
#endif
}

static bool CreateSymlinkFile(const FString &fullPath, const UString &target, bool targetIsDir, std::string &error)
{
  FString targetF = ToFString(target);
#ifdef _WIN32
  const DWORD baseFlags = targetIsDir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
  if (CreateSymbolicLinkW(fullPath.Ptr(), targetF.Ptr(),
          baseFlags | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE) == 0
      && CreateSymbolicLinkW(fullPath.Ptr(), targetF.Ptr(), baseFlags) == 0)
  {
    error = "could not create symbolic link";
    return false;
  }
#else
  if (symlink(targetF.Ptr(), fullPath.Ptr()) != 0)
  {
    error = "could not create symbolic link";
    return false;
  }
#endif
  return true;
}

static const size_t kMaxSymlinkTargetBytes = 4096;

class CBridgeMemStream Z7_final : public ISequentialOutStream, public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_1(ISequentialOutStream)
public:
  std::string Data;
  bool Failed = false;
};

Z7_COM7F_IMF(CBridgeMemStream::Write(const void *data, UInt32 size, UInt32 *processedSize))
{
  if (processedSize)
    *processedSize = size;
  if (size != 0 && data)
  {
    if (Data.size() > kMaxSymlinkTargetBytes || size > kMaxSymlinkTargetBytes - Data.size())
      Failed = true;
    else
      Data.append((const char *)data, size);
  }
  return S_OK;
}

// ---------------------------------------------------------------------------
// 7-Zip callbacks

class CBridgeOpenCallback Z7_final :
  public IArchiveOpenCallback,
  public IArchiveOpenVolumeCallback,
  public ICryptoGetTextPassword,
  public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_3(IArchiveOpenCallback, IArchiveOpenVolumeCallback, ICryptoGetTextPassword)
public:
  UString ArchiveName;
};

Z7_COM7F_IMF(CBridgeOpenCallback::SetTotal(const UInt64 * /* files */, const UInt64 * /* bytes */))
{
  return S_OK;
}

Z7_COM7F_IMF(CBridgeOpenCallback::SetCompleted(const UInt64 * /* files */, const UInt64 * /* bytes */))
{
  return S_OK;
}

Z7_COM7F_IMF(CBridgeOpenCallback::GetProperty(PROPID propID, PROPVARIANT *value))
{
  NCOM::CPropVariant prop;
  if (propID == kpidName)
    prop = ArchiveName;
  else
    return S_FALSE;
  prop.Detach(value);
  return S_OK;
}

Z7_COM7F_IMF(CBridgeOpenCallback::GetStream(const wchar_t * /* name */, IInStream **inStream))
{
  if (inStream)
    *inStream = NULL;
  return S_FALSE;
}

Z7_COM7F_IMF(CBridgeOpenCallback::CryptoGetTextPassword(BSTR *password))
{
  if (password)
    *password = NULL;
  return E_ABORT;
}

class CBridgeExtractCallback Z7_final :
  public IArchiveExtractCallback,
  public ICryptoGetTextPassword,
  public CMyUnknownImp
{
  Z7_IFACES_IMP_UNK_2(IArchiveExtractCallback, ICryptoGetTextPassword)
  Z7_IFACE_COM7_IMP(IProgress)
public:
  std::vector<EntryRecord> *Entries = nullptr;
  FString OutDir;
  UInt32 CurrentIndex = 0;
  CMyComPtr<ISequentialOutStream> CurrentStream;
  CBridgeOutStream *CurrentOut = nullptr;
  CBridgeMemStream *CurrentMemOut = nullptr;
  FString CurrentFullPath;
  size_t CurrentParentDepth = 0;
  bool CurrentDuplicateSource = false;
  std::map<std::string, std::string> OutputSources;
};

Z7_COM7F_IMF(CBridgeExtractCallback::SetTotal(UInt64 /* total */))
{
  return S_OK;
}

Z7_COM7F_IMF(CBridgeExtractCallback::SetCompleted(const UInt64 * /* completeValue */))
{
  return S_OK;
}

Z7_COM7F_IMF(CBridgeExtractCallback::CryptoGetTextPassword(BSTR *password))
{
  if (password)
    *password = NULL;
  return E_ABORT;
}

Z7_COM7F_IMF(CBridgeExtractCallback::GetStream(UInt32 index,
    ISequentialOutStream **outStream, Int32 askExtractMode))
{
  *outStream = NULL;
  CurrentStream.Release();
  CurrentOut = NULL;
  CurrentMemOut = NULL;
  CurrentFullPath.Empty();
  CurrentParentDepth = 0;
  CurrentDuplicateSource = false;
  if (!Entries || index >= Entries->size())
    return E_INVALIDARG;
  EntryRecord &entry = (*Entries)[index];
  CurrentIndex = index;

  if (askExtractMode != NArchive::NExtract::NAskMode::kExtract)
    return S_OK;
  if (entry.kind == "other")
    return S_OK;

  SafePath safe = MakeSafePath(entry.path);
  entry.output = safe.utf8;
  entry.has_output = true;
  const bool isDir = (entry.kind == "dir");
  const std::string rawPath = ToUtf8(entry.path);
  const auto found = OutputSources.find(entry.output);
  if (found != OutputSources.end())
  {
    if (found->second != rawPath)
    {
      entry.write_ok = false;
      entry.reason = "output path collides with another entry";
      return S_OK;
    }
    CurrentDuplicateSource = true;
  }
  OutputSources[entry.output] = rawPath;

  FString fullPath;
  std::string error;
  if (!EnsureOutputPath(OutDir, safe.parts, isDir, fullPath, error))
  {
    entry.write_ok = false;
    entry.reason = error;
    return S_OK;
  }

  CurrentFullPath = fullPath;
  CurrentParentDepth = safe.parts.size() <= 1 ? 0 : safe.parts.size() - 1;

  if (isDir)
    return S_OK;

  if (entry.kind == "symlink")
  {
    if (entry.symlink_in_data && !entry.has_link_target)
    {
      CBridgeMemStream *memSpec = new CBridgeMemStream;
      CMyComPtr<ISequentialOutStream> stream(memSpec);
      CurrentStream = stream;
      CurrentMemOut = memSpec;
      *outStream = stream.Detach();
      return S_OK;
    }
    entry.op_code = NArchive::NExtract::NOperationResult::kOK;
    entry.op_result = "ok";
    if (entry.link_target.empty())
    {
      entry.write_ok = false;
      entry.reason = "missing symbolic link target";
      return S_OK;
    }
    if (entry.link_target.find('\0') != std::string::npos)
    {
      entry.write_ok = false;
      entry.reason = "invalid symbolic link target";
      return S_OK;
    }
    UString target = ToUString(entry.link_target.c_str());
    if (!SymlinkTargetIsSafe(target, CurrentParentDepth, fullPath))
    {
      entry.write_ok = false;
      entry.reason = "unsafe symbolic link target";
      return S_OK;
    }
    if (CurrentDuplicateSource && !RemoveExistingOutput(fullPath))
    {
      entry.write_ok = false;
      entry.reason = "could not replace existing output";
      return S_OK;
    }
    if (!CreateSymlinkFile(fullPath, target,
        SymlinkTargetIsDirectory(fullPath, target), error))
    {
      entry.write_ok = false;
      entry.reason = error;
    }
    return S_OK;
  }

  NFind::CFileInfo existing;
  if (existing.Find(fullPath))
  {
    if (existing.IsOsSymLink() || existing.IsDir())
    {
      if (!CurrentDuplicateSource || !RemoveExistingOutput(fullPath))
      {
        entry.write_ok = false;
        entry.reason = "output path exists and is not a regular file";
        return S_OK;
      }
    }
  }

  COutFileStream *fileSpec = new COutFileStream;
  if (!fileSpec->Create_ALWAYS(fullPath))
  {
    entry.write_ok = false;
    entry.reason = "could not create output file";
    return S_OK;
  }

  CBridgeOutStream *streamSpec = new CBridgeOutStream(fileSpec);
  CMyComPtr<ISequentialOutStream> stream(streamSpec);
  CurrentStream = stream;
  CurrentOut = streamSpec;
  *outStream = stream.Detach();
  return S_OK;
}

Z7_COM7F_IMF(CBridgeExtractCallback::PrepareOperation(Int32 /* askExtractMode */))
{
  return S_OK;
}

Z7_COM7F_IMF(CBridgeExtractCallback::SetOperationResult(Int32 opRes))
{
  if (!Entries || CurrentIndex >= Entries->size())
    return S_OK;
  EntryRecord &entry = (*Entries)[CurrentIndex];
  entry.op_code = opRes;
  std::string storage;
  entry.op_result = OpResultName(opRes, storage);
  if (CurrentOut)
  {
    if (CurrentOut->HasFailed())
    {
      entry.write_ok = false;
      if (entry.reason.empty())
        entry.reason = "writing output failed";
    }
    HRESULT closeHr = CurrentOut->CloseFile();
    if (closeHr != S_OK)
    {
      entry.write_ok = false;
      if (entry.reason.empty())
        entry.reason = "closing output failed";
    }
    entry.has_written = true;
    entry.written = CurrentOut->WrittenSize();
    entry.has_crc_actual = true;
    entry.crc_actual = CurrentOut->FinalCrc();
  }
  if (CurrentMemOut)
  {
    entry.has_written = true;
    entry.written = CurrentMemOut->Data.size();
    if (opRes != NArchive::NExtract::NOperationResult::kOK)
    {
      entry.write_ok = false;
      if (entry.reason.empty())
        entry.reason = "symbolic link extraction did not complete";
    }
    else if (CurrentMemOut->Failed || CurrentMemOut->Data.size() > kMaxSymlinkTargetBytes)
    {
      entry.write_ok = false;
      if (entry.reason.empty())
        entry.reason = "symbolic link target is too large";
    }
    else if (CurrentMemOut->Data.find('\0') != std::string::npos)
    {
      entry.write_ok = false;
      if (entry.reason.empty())
        entry.reason = "invalid symbolic link target";
    }
    else if (entry.write_ok)
    {
      const std::string targetBytes = CurrentMemOut->Data;
      UString target = ToUString(targetBytes.c_str());
      std::string createError;
      if (target.IsEmpty() || !SymlinkTargetIsSafe(target, CurrentParentDepth, CurrentFullPath))
      {
        entry.write_ok = false;
        entry.reason = "unsafe symbolic link target";
      }
      else if (CurrentDuplicateSource && !RemoveExistingOutput(CurrentFullPath))
      {
        entry.write_ok = false;
        entry.reason = "could not replace existing output";
      }
      else if (!CreateSymlinkFile(CurrentFullPath, target,
          SymlinkTargetIsDirectory(CurrentFullPath, target), createError))
      {
        entry.write_ok = false;
        entry.reason = createError;
      }
      else
      {
        entry.link_target = ToUtf8(target);
        entry.has_link_target = true;
      }
    }
  }
  CurrentOut = NULL;
  CurrentMemOut = NULL;
  CurrentStream.Release();
  return S_OK;
}

// ---------------------------------------------------------------------------
// Library loading and archive opening

struct LoadedLibrary
{
  NDLL::CLibrary lib;
  Func_CreateObject create_object = NULL;
  Func_GetModuleProp get_module_prop = NULL;
  Func_GetNumberOfFormats get_number_of_formats = NULL;
  Func_GetHandlerProperty2 get_handler_property2 = NULL;
  std::string version;
  std::string error;
};

static bool LoadLibraryInfo(const UString &path, LoadedLibrary &loaded)
{
  loaded.create_object = NULL;
  loaded.get_module_prop = NULL;
  loaded.get_number_of_formats = NULL;
  loaded.get_handler_property2 = NULL;
  loaded.version.clear();
  loaded.error.clear();
  if (path.IsEmpty())
  {
    loaded.error = "library path is empty";
    return false;
  }
  if (!loaded.lib.Load(ToFString(path)))
  {
    loaded.error = "could not load 7-Zip library";
    return false;
  }
  loaded.create_object = Z7_GET_PROC_ADDRESS(
      Func_CreateObject, loaded.lib.Get_HMODULE(), "CreateObject");
  loaded.get_module_prop = Z7_GET_PROC_ADDRESS(
      Func_GetModuleProp, loaded.lib.Get_HMODULE(), "GetModuleProp");
  loaded.get_number_of_formats = Z7_GET_PROC_ADDRESS(
      Func_GetNumberOfFormats, loaded.lib.Get_HMODULE(), "GetNumberOfFormats");
  loaded.get_handler_property2 = Z7_GET_PROC_ADDRESS(
      Func_GetHandlerProperty2, loaded.lib.Get_HMODULE(), "GetHandlerProperty2");
  if (!loaded.create_object || !loaded.get_number_of_formats || !loaded.get_handler_property2)
  {
    loaded.error = "7-Zip library is missing required exports";
    return false;
  }
  if (loaded.get_module_prop)
  {
    NCOM::CPropVariant prop;
    if (loaded.get_module_prop(NModulePropID::kInterfaceType, &prop) == S_OK)
    {
      if (prop.vt != VT_UI4
          || prop.ulVal != NModuleInterfaceType::k_IUnknown_VirtDestructor_ThisModule)
      {
        loaded.error = "7-Zip library interface type is incompatible";
        return false;
      }
    }
    NCOM::CPropVariant versionProp;
    if (loaded.get_module_prop(NModulePropID::kVersion, &versionProp) == S_OK
        && versionProp.vt == VT_UI4)
    {
      const UInt32 v = versionProp.ulVal;
      char buf[32];
      snprintf(buf, sizeof(buf), "%u.%02u", (unsigned)(v >> 16), (unsigned)(v & 0xFFFF));
      loaded.version = buf;
    }
  }
  if (loaded.version.empty())
    loaded.version = "unknown";
  return true;
}

static UString ArchiveStem(const UString &archivePath)
{
  unsigned start = 0;
  for (unsigned i = 0; i < archivePath.Len(); ++i)
  {
    const wchar_t c = archivePath[i];
    if (c == L'/' || c == L'\\')
      start = i + 1;
  }
  UString name = archivePath.Ptr(start);
  for (unsigned i = name.Len(); i > 0; --i)
  {
    if (name[i - 1] == L'.')
    {
      name = name.Left(i - 1);
      break;
    }
  }
  if (name.IsEmpty())
    name = L"archive";
  return name;
}

static UString ArchiveExtensionLower(const UString &archivePath)
{
  unsigned start = 0;
  for (unsigned i = 0; i < archivePath.Len(); ++i)
  {
    const wchar_t c = archivePath[i];
    if (c == L'/' || c == L'\\')
      start = i + 1;
  }
  int dotPos = -1;
  for (unsigned i = start; i < archivePath.Len(); ++i)
  {
    if (archivePath[i] == L'.')
      dotPos = (int)i;
  }
  if (dotPos < 0 || dotPos + 1 >= (int)archivePath.Len())
    return UString();
  UString ext = archivePath.Ptr((unsigned)dotPos + 1);
  for (unsigned i = 0; i < ext.Len(); ++i)
  {
    wchar_t c = ext[i];
    if (c >= L'A' && c <= L'Z')
      ext.ReplaceOneCharAtPos(i, (wchar_t)(c - L'A' + L'a'));
  }
  return ext;
}

static void AddEntryMetadata(EntryRecord &entry, IInArchive *archive, UInt32 index,
    const UString &fallbackName)
{
  entry.index = index;
  bool present = false;
  entry.path = GetEntryString(archive, index, kpidPath, present);
  if (!present || entry.path.IsEmpty())
    entry.path = fallbackName;
  const bool isDir = GetEntryBool(archive, index, kpidIsDir);
  UString symlink;
  bool symlinkPresent = false;
  symlink = GetEntryString(archive, index, kpidSymLink, symlinkPresent);
  UString hardlink;
  bool hardlinkPresent = false;
  hardlink = GetEntryString(archive, index, kpidHardLink, hardlinkPresent);
  (void)hardlink;
  if (isDir)
    entry.kind = "dir";
  else if (symlinkPresent && !symlink.IsEmpty())
  {
    entry.kind = "symlink";
    entry.link_target = ToUtf8(symlink);
    entry.has_link_target = true;
  }
  else if (hardlinkPresent && !hardlink.IsEmpty())
  {
    entry.kind = "other";
    entry.write_ok = false;
    entry.reason = "hard links are not supported";
  }
  else
  {
    entry.kind = "file";
    UInt32 attrib = 0;
    const bool posixLink =
        GetEntryUInt32(archive, index, kpidPosixAttrib, attrib)
        && MY_LIN_S_ISLNK(attrib);
    const bool unixAttribLink =
        !posixLink
        && GetEntryUInt32(archive, index, kpidAttrib, attrib)
        && MY_LIN_S_ISLNK(attrib >> 16);
    if (posixLink || unixAttribLink)
    {
      entry.kind = "symlink";
      entry.symlink_in_data = true;
    }
  }

  UInt64 size = 0;
  if (GetEntryUInt64(archive, index, kpidSize, size))
  {
    entry.has_size = true;
    entry.declared_size = size;
  }
  UInt32 crc = 0;
  if (GetEntryUInt32(archive, index, kpidCRC, crc))
  {
    entry.has_crc_expected = true;
    entry.crc_expected = crc;
  }
}

struct OpenResult
{
  CMyComPtr<IInArchive> archive;
  bool open_ok = false;
  Int32 open_hresult = (Int32)E_FAIL;
  UString message;
};

static bool HandlerSupportsExtension(LoadedLibrary &loaded, UInt32 formatIndex,
    const UString &extension)
{
  if (extension.IsEmpty())
    return false;
  NCOM::CPropVariant prop;
  if (loaded.get_handler_property2(formatIndex, NArchive::NHandlerPropID::kExtension, &prop) != S_OK
      || prop.vt != VT_BSTR || !prop.bstrVal)
    return false;
  UString extensions = prop.bstrVal;
  UString token;
  for (unsigned i = 0; i <= extensions.Len(); ++i)
  {
    const wchar_t c = (i < extensions.Len()) ? extensions[i] : L' ';
    if (c == L' ' || c == L'\t' || c == L',')
    {
      if (!token.IsEmpty() && token == extension)
        return true;
      token.Empty();
    }
    else
    {
      if (c >= L'A' && c <= L'Z')
        token += (wchar_t)(c - L'A' + L'a');
      else
        token += c;
    }
  }
  return false;
}

static bool OpenArchiveAnyFormat(LoadedLibrary &loaded, const FString &archivePath,
    const UString &archivePathU, OpenResult &result)
{
  result.archive.Release();
  result.open_ok = false;
  result.open_hresult = (Int32)E_FAIL;
  result.message.Empty();

  CInFileStream *fileSpec = new CInFileStream;
  CMyComPtr<IInStream> file(fileSpec);
  if (!fileSpec->Open(archivePath))
  {
    result.message = L"could not open archive file";
    return false;
  }

  UInt32 numFormats = 0;
  if (loaded.get_number_of_formats(&numFormats) != S_OK || numFormats == 0)
  {
    result.message = L"could not enumerate archive handlers";
    return false;
  }
  if (numFormats > 512)
    numFormats = 512;

  const UString extension = ArchiveExtensionLower(archivePathU);
  if (extension != L"zip" && extension != L"rar" && extension != L"7z")
  {
    result.message = L"unsupported archive extension";
    return false;
  }
  bool extensionMatched = false;
  for (UInt32 i = 0; i < numFormats; ++i)
  {
    if (!HandlerSupportsExtension(loaded, i, extension))
      continue;
    extensionMatched = true;
    NCOM::CPropVariant prop;
    if (loaded.get_handler_property2(i, NArchive::NHandlerPropID::kClassID, &prop) != S_OK)
      continue;
    if (prop.vt != VT_BSTR || !prop.bstrVal || SysStringByteLen(prop.bstrVal) != sizeof(GUID))
      continue;
    GUID clsid;
    memcpy(&clsid, prop.bstrVal, sizeof(GUID));
    CMyComPtr<IInArchive> archive;
    if (loaded.create_object(&clsid, &IID_IInArchive, (void **)&archive) != S_OK || !archive)
      continue;
    file->Seek(0, STREAM_SEEK_SET, NULL);
    CBridgeOpenCallback *openCallbackSpec = new CBridgeOpenCallback;
    openCallbackSpec->ArchiveName = archivePathU;
    CMyComPtr<IArchiveOpenCallback> openCallback(openCallbackSpec);
    const UInt64 scanSize = 1 << 23;
    const HRESULT hr = archive->Open(file, &scanSize, openCallback);
    if (hr == S_OK)
    {
      result.archive = archive;
      result.open_ok = true;
      result.open_hresult = 0;
      return true;
    }
    result.open_hresult = (Int32)hr;
  }
  if (result.message.IsEmpty())
  {
    if (!extensionMatched)
      result.message = L"no archive handler matches this file extension";
    else
      result.message = L"no archive handler could open the file";
  }
  return false;
}

// ---------------------------------------------------------------------------
// Extraction and report writing

struct ReportOptions
{
  UString library;
  UString archive;
  UString outDir;
  UString report;
  UInt32 threads = 0;
};

struct ReportData
{
  std::string library_version;
  std::string archive;
  std::string open_result = "error";
  Int32 open_hresult = (Int32)E_FAIL;
  std::string open_message;
  std::vector<std::string> error_flags;
  std::vector<std::string> warning_flags;
  Int32 extract_hresult = 0;
  std::vector<EntryRecord> entries;
  std::string archive_status = "error";
};

static bool WriteReportFile(const FString &path, const ReportData &report)
{
  FILE *out = OpenOutputFile(path);
  if (!out)
    return false;
  fputs("{\"v\":1,\"tool\":\"7zbridge\",\"report_v\":1,\"library_version\":", out);
  JsonString(out, report.library_version);
  fputs(",\"archive\":", out);
  JsonString(out, report.archive);
  fputs(",\"open\":{\"result\":", out);
  JsonString(out, report.open_result);
  fputs(",\"hresult\":", out);
  fprintf(out, "%d", (int)report.open_hresult);
  fputs(",\"error_flags\":[", out);
  for (size_t i = 0; i < report.error_flags.size(); ++i)
  {
    if (i) fputc(',', out);
    JsonString(out, report.error_flags[i]);
  }
  fputs("],\"warning_flags\":[", out);
  for (size_t i = 0; i < report.warning_flags.size(); ++i)
  {
    if (i) fputc(',', out);
    JsonString(out, report.warning_flags[i]);
  }
  fputs("],\"message\":", out);
  if (report.open_message.empty())
    fputs("null", out);
  else
    JsonString(out, report.open_message);
  fputs("},\"entries\":[", out);
  for (size_t i = 0; i < report.entries.size(); ++i)
  {
    const EntryRecord &entry = report.entries[i];
    if (i) fputc(',', out);
    fputs("{\"index\":", out);
    WriteUInt(out, entry.index);
    fputs(",\"path\":", out);
    JsonString(out, ToUtf8(entry.path));
    fputs(",\"output\":", out);
    JsonStringOrNull(out, entry.output, entry.has_output);
    fputs(",\"kind\":", out);
    JsonString(out, entry.kind);
    fputs(",\"declared_size\":", out);
    if (entry.has_size) WriteUInt(out, entry.declared_size); else fputs("null", out);
    fputs(",\"written\":", out);
    if (entry.has_written) WriteUInt(out, entry.written); else fputs("null", out);
    fputs(",\"crc_expected\":", out);
    if (entry.has_crc_expected) WriteUInt(out, entry.crc_expected); else fputs("null", out);
    fputs(",\"crc_actual\":", out);
    if (entry.has_crc_actual) WriteUInt(out, entry.crc_actual); else fputs("null", out);
    fputs(",\"op_code\":", out);
    fprintf(out, "%d", (int)entry.op_code);
    fputs(",\"op_result\":", out);
    JsonString(out, entry.op_result);
    fputs(",\"write_ok\":", out);
    fputs(entry.write_ok ? "true" : "false", out);
    fputs(",\"reason\":", out);
    if (entry.reason.empty()) fputs("null", out); else JsonString(out, entry.reason);
    fputs(",\"link_target\":", out);
    JsonStringOrNull(out, entry.link_target, entry.has_link_target);
    fputc('}', out);
  }
  fputs("],\"archive_status\":", out);
  JsonString(out, report.archive_status);
  fputs("}\n", out);
  const bool ok = ferror(out) == 0;
  const int closed = fclose(out);
  return ok && closed == 0;
}

static void ComputeArchiveStatus(ReportData &report)
{
  bool has_error = false;
  bool has_warning = !report.warning_flags.empty();
  for (const std::string &flag : report.error_flags)
  {
    if (flag == "unexpected_end")
      has_warning = true;
    else
      has_error = true;
  }
  if (report.open_result != "ok")
    has_error = true;
  if (report.extract_hresult != S_OK && report.extract_hresult != S_FALSE)
    has_error = true;
  else if (report.extract_hresult == S_FALSE)
    has_warning = true;
  for (const EntryRecord &entry : report.entries)
  {
    if (!entry.write_ok)
      has_error = true;
    if (entry.op_result == "ok")
      continue;
    if (entry.op_result == "data_after_end" || entry.op_result == "unexpected_end")
      has_warning = true;
    else
      has_error = true;
  }
  if (has_error)
    report.archive_status = "error";
  else if (has_warning)
    report.archive_status = "warning";
  else
    report.archive_status = "ok";
}

static int ExtractCommand(LoadedLibrary &loaded, const ReportOptions &options)
{
  ReportData report;
  report.library_version = loaded.version;
  report.archive = ToUtf8(options.archive);
  report.open_hresult = (Int32)E_FAIL;

  FString outDir = ToFString(options.outDir);
  NName::NormalizeDirPathPrefix(outDir);
  bool outDirOk = NDir::CreateComplexDir(outDir);
  if (!outDirOk && !NFind::DoesDirExist(outDir))
  {
    report.open_result = "error";
    report.open_hresult = (Int32)E_FAIL;
    report.open_message = "could not create output directory";
    report.archive_status = "error";
  }
  else
  {
    OpenResult openResult;
    const FString archivePath = ToFString(options.archive);
    const UString fallbackName = ArchiveStem(options.archive);
    if (OpenArchiveAnyFormat(loaded, archivePath, options.archive, openResult))
    {
      report.open_result = "ok";
      report.open_hresult = 0;
      IInArchive *archive = openResult.archive;

      UInt32 errorFlags = 0;
      if (GetArchiveUInt32(archive, kpidErrorFlags, errorFlags))
        AddFlagNames(errorFlags, report.error_flags);
      UInt32 warningFlags = 0;
      if (GetArchiveUInt32(archive, kpidWarningFlags, warningFlags))
        AddFlagNames(warningFlags, report.warning_flags);
      bool messagePresent = false;
      UString archiveError = GetArchiveString(archive, kpidError, messagePresent);
      if (messagePresent && !archiveError.IsEmpty())
        report.open_message = ToUtf8(archiveError);

      if (options.threads > 0)
      {
        CMyComPtr<ISetProperties> setProps;
        if (archive->QueryInterface(IID_ISetProperties, (void **)&setProps) == S_OK && setProps)
        {
          const wchar_t *names[] = { L"mt" };
          NCOM::CPropVariant values[1];
          values[0] = (UInt32)options.threads;
          setProps->SetProperties(names, values, 1);
        }
      }

      UInt32 numItems = 0;
      if (archive->GetNumberOfItems(&numItems) == S_OK && numItems <= 10000000u)
      {
        report.entries.resize(numItems);
        for (UInt32 i = 0; i < numItems; ++i)
          AddEntryMetadata(report.entries[i], archive, i, fallbackName);

        CBridgeExtractCallback *callbackSpec = new CBridgeExtractCallback;
        CMyComPtr<IArchiveExtractCallback> callback(callbackSpec);
        callbackSpec->Entries = &report.entries;
        callbackSpec->OutDir = outDir;
        const HRESULT hr = archive->Extract(NULL, (UInt32)(Int32)(-1), 0, callback);
        report.extract_hresult = (Int32)hr;
        if (hr != S_OK)
        {
          if (report.open_message.empty())
            report.open_message = "archive extraction failed";
        }
      }
      else
      {
        report.extract_hresult = (Int32)E_FAIL;
        if (report.open_message.empty())
          report.open_message = "archive has too many or invalid entries";
      }
      archive->Close();
    }
    else
    {
      report.open_result = "error";
      report.open_hresult = openResult.open_hresult;
      report.open_message = openResult.message.IsEmpty() ? "" : ToUtf8(openResult.message);
      report.archive_status = "error";
    }
  }

  ComputeArchiveStatus(report);
  if (!WriteReportFile(ToFString(options.report), report))
  {
    PrintError("7zbridge could not write the extraction report");
    return 1;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Command line

static void PrintProtocolLine(const LoadedLibrary &loaded)
{
  fputs("{\"v\":1,\"tool\":\"7zbridge\",\"report_v\":1,\"library_version\":", stdout);
  JsonString(stdout, loaded.version);
  fputs("}\n", stdout);
  fflush(stdout);
}

static bool ParseExtractOptions(const std::vector<UString> &args, size_t start,
    ReportOptions &options, std::string &error)
{
  for (size_t i = start; i < args.size(); ++i)
  {
    const UString &arg = args[i];
    if (arg == L"--library" || arg == L"--archive" || arg == L"--out"
        || arg == L"--report" || arg == L"--threads")
    {
      if (i + 1 >= args.size())
      {
        error = "missing option value";
        return false;
      }
      const UString &value = args[++i];
      if (arg == L"--library")
        options.library = value;
      else if (arg == L"--archive")
        options.archive = value;
      else if (arg == L"--out")
        options.outDir = value;
      else if (arg == L"--report")
        options.report = value;
      else
      {
        AString valueA = UnicodeStringToMultiByte(value, CP_UTF8);
        char *end = NULL;
        const unsigned long parsed = strtoul(valueA.Ptr(), &end, 10);
        if (valueA.IsEmpty() || end == NULL || *end != 0 || parsed > 1024)
        {
          error = "invalid thread count";
          return false;
        }
        options.threads = (UInt32)parsed;
      }
    }
    else
    {
      error = "unknown argument";
      return false;
    }
  }
  if (options.archive.IsEmpty() || options.outDir.IsEmpty() || options.report.IsEmpty())
  {
    error = "extract requires --archive, --out, and --report";
    return false;
  }
  return true;
}

static FString GetBridgeDirPrefix()
{
#ifdef _WIN32
  return NDLL::GetModuleDirPrefix();
#else
  char buf[4096];
  const ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (len <= 0)
    return FString("./");
  buf[len] = 0;
  FString s(buf);
  const int pos = s.ReverseFind_PathSepar();
  if (pos >= 0)
    s.DeleteFrom((unsigned)(pos + 1));
  if (s.IsEmpty())
    s = "./";
  return s;
#endif
}

int main(int argc, char **argv)
{
  (void)argc;
  (void)argv;
  CrcGenerateTable();

  std::vector<UString> args;
#ifdef _WIN32
  {
    UStringVector commandStrings;
    UString commandLine;
    commandLine = GetCommandLineW();
    NCommandLineParser::SplitCommandLine(commandLine, commandStrings);
    for (unsigned i = 1; i < commandStrings.Size(); ++i)
      args.push_back(commandStrings[i]);
  }
#else
  for (int i = 1; i < argc; ++i)
    args.push_back(MultiByteToUnicodeString(AString(argv[i]), CP_UTF8));
#endif

  if (args.empty())
  {
    PrintError("7zbridge requires --protocol or extract");
    return 2;
  }

  UString libraryPath;
  bool protocol = false;
  bool hasProtocolArg = false;
  bool extract = false;

  if (args[0] == L"--protocol")
    protocol = true;
  else if (args[0] == L"extract")
    extract = true;

  if (protocol)
  {
    for (size_t i = 1; i < args.size(); ++i)
    {
      if (args[i] == L"--library" && i + 1 < args.size())
        libraryPath = args[++i];
      else
      {
        PrintError("unknown argument for --protocol");
        return 2;
      }
    }
  }
  else if (extract)
  {
    ReportOptions options;
    std::string error;
    if (!ParseExtractOptions(args, 1, options, error))
    {
      PrintError(error.c_str());
      return 2;
    }
    libraryPath = options.library;
    if (libraryPath.IsEmpty())
    {
#ifdef _WIN32
      libraryPath = GetBridgeDirPrefix() + FTEXT("7z.dll");
#else
      libraryPath = GetBridgeDirPrefix() + FTEXT("7z.so");
#endif
    }
    LoadedLibrary loaded;
    if (!LoadLibraryInfo(libraryPath, loaded))
    {
      PrintError(loaded.error.c_str());
      return 1;
    }
    return ExtractCommand(loaded, options);
  }
  else
  {
    // Allow --library before --protocol as well.
    for (size_t i = 0; i < args.size(); ++i)
    {
      if (args[i] == L"--protocol")
      {
        hasProtocolArg = true;
      }
      else if (args[i] == L"--library" && i + 1 < args.size())
      {
        ++i;
      }
      else
      {
        PrintError("unknown argument");
        return 2;
      }
    }
    if (!hasProtocolArg)
    {
      PrintError("7zbridge requires --protocol or extract");
      return 2;
    }
    for (size_t i = 0; i < args.size(); ++i)
    {
      if (args[i] == L"--library" && i + 1 < args.size())
      {
        libraryPath = args[i + 1];
        ++i;
      }
    }
    protocol = true;
  }

  if (protocol)
  {
    if (libraryPath.IsEmpty())
    {
#ifdef _WIN32
      libraryPath = GetBridgeDirPrefix() + FTEXT("7z.dll");
#else
      libraryPath = GetBridgeDirPrefix() + FTEXT("7z.so");
#endif
    }
    LoadedLibrary loaded;
    if (!LoadLibraryInfo(libraryPath, loaded))
    {
      PrintError(loaded.error.c_str());
      return 1;
    }
    PrintProtocolLine(loaded);
    return 0;
  }
  return 0;
}
