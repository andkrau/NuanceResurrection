#include "archive.h"
#include "iso9660.h"
#include "NuonEnvironment.h"
#include "player_rom.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <ctime>
#ifdef NUANCE_NO_SUBPROCESS
  // Not <filesystem>: its declarations are marked unavailable below iOS 13, and the deployment target here is lower than that
  #include <ftw.h>
#endif

#include "libchdr/chd.h"
#include "miniz.h"

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
  #include <shellapi.h>
  #define PATH_SEP '\\'
  #define strcasecmp _stricmp
#else
  #include <sys/stat.h>
  #include <dirent.h>
  #include <unistd.h>
  #include <strings.h>
  #define PATH_SEP '/'
#endif

// Defined in NuanceMain(_linux).cpp
// MediaRead() reads runtime data files directly from the ISO via this
extern std::string g_ISOPath;
extern std::string g_ISOPrefix;
extern NuonEnvironment nuonEnv;

namespace {

// Boot file names we look for (case-insensitive)
// The in-archive directory prefix (NUON/, nuon/, Nuon/) is handled by callers
static const char* const kBootFileNames[] = { "nuon.run", "NUON.CD", "cd_app.cof", nullptr };

// Inside the ISO, additionally try these full path candidates
static const char* const kIsoBootPaths[] = {
  "NUON/nuon.run", "NUON/NUON.CD", "NUON/cd_app.cof",
  "nuon/nuon.run", "nuon/NUON.CD", "nuon/cd_app.cof",
  "Nuon/nuon.run", "Nuon/NUON.CD", "Nuon/cd_app.cof",
  // CD discs may have the files in the root directory
  "nuon.run", "NUON.CD", "cd_app.cof",
  nullptr
};

static std::vector<std::string> g_tempPaths; // Temp paths created by us (files and dirs); cleaned up by CleanupArchives()

#ifndef _WIN32
std::vector<std::string> g_tempMounts; // Paths we mounted via FUSE (need fusermount -uz, not just rmdir)
#endif

bool HasExtensionICase(const std::string& s, const char* ext)
{
  const size_t slen = s.size();
  const size_t elen = strlen(ext);
  if (slen < elen) return false;
  return strcasecmp(s.c_str() + slen - elen, ext) == 0;
}

bool IsIsoPath(const std::string& s)
{
  return HasExtensionICase(s, ".iso") || HasExtensionICase(s, ".img");
}

// Raw CD images: whole sectors (2352 bytes, or 2448 with the subchannel data, as .mdf files have)
bool IsRawCdPath(const std::string& s)
{
  return HasExtensionICase(s, ".mdf") || HasExtensionICase(s, ".bin");
}

bool IsZipPath(const std::string& s)
{
  return HasExtensionICase(s, ".zip");
}

// CHD detection probes the first 8 bytes for the "MComprHD" magic rather than trusting the .chd extension,
// so renamed files (or extensions like .gz/.bin that some tools default to) still resolve
bool IsChdPath(const std::string& s)
{
  if (HasExtensionICase(s, ".chd")) return true;
  FILE* fp = fopen(s.c_str(), "rb");
  if (!fp) return false;
  char magic[8] = {};
  const size_t n = fread(magic, 1, 8, fp);
  fclose(fp);
  return n == 8 && memcmp(magic, "MComprHD", 8) == 0;
}

#ifndef _WIN32
bool IsOtherArchivePath(const std::string& s)
{
  static const char* exts[] = { ".7z", ".gz", ".rar", ".bz2", ".xz", nullptr };
  for (const char** e = exts; *e; e++)
    if (HasExtensionICase(s, *e)) return true;
  return false;
}
#endif

// Common helper: open an ISO, find a NUON boot file inside it, extract that
// boot file to <tempDir>/<subdir>/<bootname>, set g_ISOPath/g_ISOPrefix so
// MediaRead can pull data files from the ISO at runtime. Returns the path to
// the extracted boot file, or "" on failure.
std::string ExtractIsoBootAndArmDataReads(const char* isoPath, const std::string& tempDir)
{
  ISO9660Reader reader;
  if (!reader.open(isoPath))
    return std::string();

  uint32_t lba, fsize;
  const char* foundPath = nullptr;
  for (const char* const* f = kIsoBootPaths; *f; f++) {
    if (reader.findFile(*f, lba, fsize)) { foundPath = *f; break; }
  }

  // A video disc: the DVD player's firmware ROM, if one is configured, plays it. So does a NUON
  // enhanced movie: its nuon.run is signed as one (byte 6 of the Bles header is 1, 0 for a game)
  // and the player starts it once it has mounted the disc.
  const std::string& rom = nuonEnv.playerROMFile;
  if (!rom.empty() && reader.findFile("VIDEO_TS/VIDEO_TS.IFO", lba, fsize)) {
    uint8_t bles[8] = {};
    const bool bEnhanced = foundPath &&
      (reader.readFileStart(foundPath, bles, sizeof(bles)) == sizeof(bles)) &&
      (memcmp(bles, "Bles", 4) == 0) && (bles[6] == 1);
    if ((!foundPath || bEnhanced) && PlayerROM_IsImage(rom.c_str())) {
      reader.close();
      g_ISOPath   = isoPath;
      g_ISOPrefix = "VIDEO_TS";
      PlayerROM_SetDisc(isoPath);
      return rom;
    }
  }

  if (!foundPath) {
    reader.close();
    return std::string();
  }

  std::string ff(foundPath);
  const size_t slash = ff.find('/');
  const std::string subdir   = (slash != std::string::npos) ? ff.substr(0, slash) : std::string();
  const std::string bootName = (slash != std::string::npos) ? ff.substr(slash + 1) : ff;

  // (a boot file in the root directory goes to the temp folder itself)
  const std::string nuonDir = subdir.empty() ? tempDir : tempDir + PATH_SEP + subdir;
  if (!subdir.empty()) {
#ifdef _WIN32
    CreateDirectoryA(nuonDir.c_str(), NULL);
#else
    mkdir(nuonDir.c_str(), 0755);
#endif
  }

  const std::string dstPath = nuonDir + PATH_SEP + bootName;
  const bool ok = reader.extractFile(foundPath, dstPath.c_str());
  reader.close();
  if (!ok) return std::string();

  g_ISOPath   = isoPath;
  g_ISOPrefix = subdir;
  return dstPath;
}

// Write the 2048 byte user data of each sector of a raw CD image (mode 1 or mode 2 form 1) to
// <tempDir>/extracted.iso. The sector size is found from the sync pattern and the ISO9660 volume
// descriptor in sector 16. Returns the ISO path, or "" if the image is not a raw CD data image.
std::string ExtractRawCdToIso(const char* rawPath, const std::string& tempDir)
{
  FILE* in = fopen(rawPath, "rb");
  if (!in) return std::string();
  static const uint8_t sync[12] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
  static const uint32_t sizes[] = { 2352, 2448 };
  uint32_t sectorSize = 0, dataOffset = 0;
  for (const uint32_t size : sizes) {
    uint8_t s[2448];
    if (fseek(in, (long)(16 * size), SEEK_SET) != 0 || fread(s, 1, size, in) != size) continue;
    if (memcmp(s, sync, 12) != 0) continue;
    const uint32_t offset = (s[15] == 2) ? 24 : 16;
    if (memcmp(&s[offset + 1], "CD001", 5) == 0) { sectorSize = size; dataOffset = offset; break; }
  }
  if (!sectorSize) { fclose(in); return std::string(); }

  const std::string isoPath = tempDir + PATH_SEP + "extracted.iso";
  FILE* out = fopen(isoPath.c_str(), "wb");
  if (!out) { fclose(in); return std::string(); }
  fseek(in, 0, SEEK_SET);
  std::vector<uint8_t> s(sectorSize);
  while (fread(s.data(), 1, sectorSize, in) == sectorSize)
    fwrite(&s[dataOffset], 1, 2048, out);
  fclose(out);
  fclose(in);
  return isoPath;
}

std::string MakeTempDir()
{
#ifdef _WIN32
  char tempPath[MAX_PATH];
  if (!GetTempPathA(MAX_PATH, tempPath)) return std::string();

  for (int attempt = 0; attempt < 100; attempt++) {
    char dirName[MAX_PATH];
    snprintf(dirName, sizeof(dirName), "%snuance_%08x_%d",
             tempPath, (unsigned)GetTickCount(), attempt);
    if (CreateDirectoryA(dirName, NULL))
      return dirName;
  }
  return std::string();
#else
  // TMPDIR if it is set, /tmp otherwise. Android has no /tmp: a frontend
  // there points TMPDIR at its cache directory before loading a game.
  const char * const base = getenv("TMPDIR");
  std::string tmpl = std::string((base && *base) ? base : "/tmp");
  if(tmpl.back() == '/') tmpl.pop_back();
  tmpl += "/nuance_XXXXXX";
  char* dir = mkdtemp(&tmpl[0]);
  return dir ? std::string(dir) : std::string();
#endif
}

// Decompress a CHD-DVD into a plain ISO under tempDir using vendored libchdr
// (third_party/libchdr/). NUON discs are single-track DVD-Video, so the CHD
// hunks decompress straight into 2048-byte-sector ISO data that
// ISO9660Reader opens unchanged.
//
// A CHD made with "chdman createcd" is laid out differently, and people do
// make them that way from NUON images: every sector is a 2448-byte CD frame
// (2352 bytes of sector, then 96 of subcode), with the 2048 bytes of data
// either at the start of the frame (a "cooked" MODE1 track, which is what
// createcd makes from an .iso) or after a 16-byte header (raw MODE1), or a
// 24-byte one (raw MODE2 form 1). Those are unpacked to the same plain ISO,
// a frame at a time; the raw kinds are recognised by their sync pattern. Returns
// the path to the produced ISO, or "" on failure. The caller is responsible
// for adding the path to g_tempPaths so it gets cleaned up on shutdown.
std::string ExtractChdToIso(const char* chdPath, const std::string& tempDir)
{
  chd_file* chd = nullptr;
  const chd_error openErr = chd_open(chdPath, CHD_OPEN_READ, nullptr, &chd);
  if (openErr != CHDERR_NONE) {
    fprintf(stderr, "chd_open(%s) failed: %s\n", chdPath, chd_error_string(openErr));
    return std::string();
  }

  const chd_header* hdr = chd_get_header(chd);
  if (!hdr || hdr->hunkbytes == 0 || hdr->logicalbytes == 0) {
    fprintf(stderr, "chd_get_header(%s) returned an unusable header\n", chdPath);
    chd_close(chd);
    return std::string();
  }

  const std::string isoPath = tempDir + PATH_SEP + "extracted.iso";
  FILE* out = fopen(isoPath.c_str(), "wb");
  if (!out) {
    fprintf(stderr, "Cannot create %s\n", isoPath.c_str());
    chd_close(chd);
    return std::string();
  }

  // CD frames, when the unit is one and the hunks hold whole ones.
  constexpr uint32_t kCdFrame = 2448, kSector = 2048;
  const bool bCdFrames = hdr->unitbytes == kCdFrame && (hdr->hunkbytes % kCdFrame) == 0;

  std::vector<uint8_t> hunk(hdr->hunkbytes);
  uint64_t remaining = hdr->logicalbytes;
  for (uint32_t i = 0; i < hdr->hunkcount && remaining > 0; i++) {
    const chd_error readErr = chd_read(chd, i, hunk.data());
    if (readErr != CHDERR_NONE) {
      fprintf(stderr, "chd_read(hunk %u) failed: %s\n", i, chd_error_string(readErr));
      fclose(out);
      chd_close(chd);
      return std::string();
    }
    if (bCdFrames) {
      static const uint8_t sync[12] = { 0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00 };
      for (uint32_t f = 0; f + kCdFrame <= hdr->hunkbytes && remaining >= kCdFrame; f += kCdFrame, remaining -= kCdFrame) {
        const uint8_t* frame = hunk.data() + f;
        const uint32_t dataAt = memcmp(frame, sync, sizeof(sync)) != 0 ? 0 : (frame[15] == 2 ? 24 : 16);
        if (fwrite(frame + dataAt, 1, kSector, out) != kSector) {
          fprintf(stderr, "Short write to %s\n", isoPath.c_str());
          fclose(out);
          chd_close(chd);
          return std::string();
        }
      }
      if (remaining < kCdFrame) remaining = 0;
      continue;
    }
    // Last hunk may overshoot logicalbytes; clip to the declared size so the
    // produced ISO matches the original byte-for-byte.
    const size_t writeBytes = (remaining < hdr->hunkbytes) ? (size_t)remaining : hdr->hunkbytes;
    if (fwrite(hunk.data(), 1, writeBytes, out) != writeBytes) {
      fprintf(stderr, "Short write to %s\n", isoPath.c_str());
      fclose(out);
      chd_close(chd);
      return std::string();
    }
    remaining -= writeBytes;
  }

  fclose(out);
  chd_close(chd);
  fprintf(stderr, "Extracted CHD%s: %s -> %s (%llu bytes in the CHD)\n", bCdFrames ? " (CD frames)" : "",
          chdPath, isoPath.c_str(), (unsigned long long)hdr->logicalbytes);
  return isoPath;
}

// ZIP handling via miniz, on every platform (it's linked in everywhere for libchdr's zlib codec anyway).
// Returns the basename portion of a path (after the last '/' or '\')
const char* Basename(const char* path)
{
  const char* a = strrchr(path, '/');
  const char* b = strrchr(path, '\\');
  const char* sep = (a > b) ? a : b;
  return sep ? sep + 1 : path;
}

// Create every parent directory of a file path. Best-effort: ignores failures
// (which include "already exists"). Walks each separator in the path and tries
// creates each prefix.
void MakeDirsRecursive(const std::string& filePath)
{
  for (size_t i = 1; i < filePath.size(); i++) {
    if (filePath[i] == '\\' || filePath[i] == '/') {
      const std::string prefix = filePath.substr(0, i);
#ifdef _WIN32
      CreateDirectoryA(prefix.c_str(), NULL);
#else
      mkdir(prefix.c_str(), 0755);
#endif
    }
  }
}

// Walk a zip looking for an inner ISO and a direct boot file.
//
// If an inner ISO is found, only that ISO is extracted (caller will then open
// it with ISO9660Reader and read runtime data files from the ISO at original
// LBAs - much faster than extracting every entry).
//
// If no inner ISO but a boot file is found, every entry is extracted with its
// directory structure preserved, so that `MediaRead` can later locate any data
// files the game opens at runtime.
//
// Returns true if at least one of outBoot or outIso is filled.
bool ExtractZipBootOrIso(const char* zipPath, const std::string& tempDir, std::string& outBoot, std::string& outIso)
{
  mz_zip_archive zip;
  memset(&zip, 0, sizeof(zip));
  if (!mz_zip_reader_init_file(&zip, zipPath, 0))
    return false;

  const mz_uint numFiles = mz_zip_reader_get_num_files(&zip);

  // Pass 1: scan for indices of interest. Don't extract anything yet
  int innerIsoIdx = -1;
  int bootIdx     = -1;
  std::string innerIsoBasename;

  for (mz_uint i = 0; i < numFiles; i++) {
    if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;

    const char* base = Basename(st.m_filename);

    if (innerIsoIdx < 0) {
      const size_t blen = strlen(base);
      if (blen >= 4 && (strcasecmp(base + blen - 4, ".iso") == 0 ||
                        strcasecmp(base + blen - 4, ".img") == 0)) {
        innerIsoIdx = (int)i;
        innerIsoBasename = base;
      }
    }
    if (bootIdx < 0) {
      for (const char* const* bp = kBootFileNames; *bp; bp++) {
        if (strcasecmp(base, *bp) == 0) { bootIdx = (int)i; break; }
      }
    }
  }

  // Inner ISO takes priority - extract just it
  if (innerIsoIdx >= 0) {
    const std::string out = tempDir + PATH_SEP + innerIsoBasename;
    if (mz_zip_reader_extract_to_file(&zip, innerIsoIdx, out.c_str(), 0))
      outIso = out;
    mz_zip_reader_end(&zip);
    return !outIso.empty();
  }

  // No inner ISO: if a boot file is present, extract every entry preserving
  // directory structure so runtime data reads can find their files on disk
  if (bootIdx >= 0) {
    for (mz_uint i = 0; i < numFiles; i++) {
      if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
      mz_zip_archive_file_stat st;
      if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;

      // Build destination path with native separators.
      std::string dst = tempDir;
      dst += PATH_SEP;
      for (const char* p = st.m_filename; *p; p++)
        dst += (*p == '/' || *p == '\\') ? PATH_SEP : *p;

      MakeDirsRecursive(dst);

      if (mz_zip_reader_extract_to_file(&zip, i, dst.c_str(), 0)) {
        if ((int)i == bootIdx) outBoot = dst;
      }
    }
  }

  mz_zip_reader_end(&zip);
  return !outBoot.empty() || !outIso.empty();
}

#ifdef _WIN32
// Nothing to mount: ISO, ZIP and CHD are all read in-process (see
// ResolveGameFile), and other archive formats are not supported.

#elif defined(NUANCE_NO_SUBPROCESS)

// iOS and tvOS have neither system() nor popen(), and none of fuseiso,
// fuse-zip, archivemount or 7z exists to call even if they did. The in-process
// readers above - miniz for zip, libchdr for chd, iso9660 for iso - cover
// every format this path was a fallback for, so it stands down rather than
// pretending to mount something.

#else // _WIN32 // Linux-only: FUSE-based mount / extract logic

std::string PopenLine(const std::string& cmd)
{
  FILE* fp = popen(cmd.c_str(), "r");
  if (!fp) return std::string();
  char buf[1024] = {};
  if (fgets(buf, sizeof(buf), fp)) {
    const size_t len = strlen(buf);
    if (len > 0 && buf[len-1] == '\n') buf[len-1] = '\0';
  }
  pclose(fp);
  return buf;
}

std::string MountPath(const char* archivePath)
{
  const std::string mountPoint = MakeTempDir();
  if (mountPoint.empty()) return std::string();

  const std::string path(archivePath);
  std::string cmd;
  int ret = -1;

  const bool isIso = IsIsoPath(path);
  const bool isZip = IsZipPath(path);

  if (isIso) {
    cmd = "fuseiso \"" + path + "\" \"" + mountPoint + "\" 2>/dev/null";
    ret = system(cmd.c_str());
    if (ret != 0) {
      // Last resort: extract NUON dir via 7z (not a mount - don't track for fusermount)
      cmd = "7z x -y -o\"" + mountPoint + "\" \"" + path + "\" NUON/ nuon/ Nuon/ > /dev/null 2>&1";
      ret = system(cmd.c_str());
      if (ret == 0) {
        fprintf(stderr, "Extracted NUON dir from ISO: %s\n", path.c_str());
        g_tempPaths.push_back(mountPoint);
        return mountPoint;
      }
    }
  }
  if (ret != 0 && isZip) {
    cmd = "mount-zip \"" + path + "\" \"" + mountPoint + "\" 2>/dev/null";
    ret = system(cmd.c_str());
  }
  if (ret != 0 && isZip) {
    cmd = "fuse-zip -r \"" + path + "\" \"" + mountPoint + "\" 2>/dev/null";
    ret = system(cmd.c_str());
  }
  if (ret != 0) {
    cmd = "archivemount -o readonly \"" + path + "\" \"" + mountPoint + "\" 2>/dev/null";
    ret = system(cmd.c_str());
  }

  if (ret != 0) {
    fprintf(stderr, "Failed to mount: %s\n", archivePath);
    rmdir(mountPoint.c_str());
    return std::string();
  }

  fprintf(stderr, "Mounted: %s -> %s\n", archivePath, mountPoint.c_str());
  g_tempMounts.push_back(mountPoint);
  return mountPoint;
}

std::string MountAndFind(const char* archivePath)
{
  fprintf(stderr, "Mounting: %s\n", archivePath);

  const std::string mp = MountPath(archivePath);
  if (mp.empty()) return std::string();

  std::string result = PopenLine(
      "find \"" + mp + "\" -maxdepth 5 \\( -iname 'nuon.run' -o -iname 'NUON.CD' \\) -print -quit 2>/dev/null");

  if (result.empty()) {
    const std::string iso = PopenLine(
        "find \"" + mp + "\" -maxdepth 2 \\( -iname '*.iso' -o -iname '*.img' \\) -print -quit 2>/dev/null");
    if (!iso.empty()) {
      fprintf(stderr, "Found ISO inside: %s\n", iso.c_str());
      const std::string isoTempDir = MakeTempDir();
      if (!isoTempDir.empty()) {
        g_tempPaths.push_back(isoTempDir);
        const std::string boot = ExtractIsoBootAndArmDataReads(iso.c_str(), isoTempDir);
        if (!boot.empty()) {
          fprintf(stderr, "  ISO data path: %s/%s/\n", iso.c_str(), g_ISOPrefix.c_str());
          result = boot;
        }
      }
    }
  }

  if (result.empty())
    result = PopenLine(
        "find \"" + mp + "\" -maxdepth 5 -iname 'cd_app.cof' -print -quit 2>/dev/null");

  if (result.empty()) {
    fprintf(stderr, "No NUON game found in: %s\n", archivePath);
    return std::string();
  }

  fprintf(stderr, "Found: %s\n", result.c_str());
  return result;
}

#endif // _WIN32

} // anonymous namespace

//

std::string ResolveGameFile(const char* inputPath)
{
  if (!inputPath || !*inputPath) return std::string();
  const std::string input(inputPath);
  PlayerROM_SetDisc(std::string()); // a video disc sets it again

  // CHD: decompress to a temp ISO with the vendored libchdr and then handle
  // the produced ISO exactly like a regular ISO input. Same code path on
  // Windows and Linux; on Linux we deliberately skip the FUSE-mount path (no
  // point mounting a flat ISO we just produced).
  if (IsChdPath(input)) {
    const std::string tempDir = MakeTempDir();
    if (tempDir.empty()) return std::string();
    g_tempPaths.push_back(tempDir);
    const std::string iso = ExtractChdToIso(inputPath, tempDir);
    if (iso.empty()) return std::string();
    g_tempPaths.push_back(iso);
    return ExtractIsoBootAndArmDataReads(iso.c_str(), tempDir);
  }

  // Raw CD images: the data track as a temp ISO, then as an ISO input. An image of 2048 byte
  // sectors (a DVD .mdf) is an ISO already.
  if (IsRawCdPath(input)) {
    const std::string tempDir = MakeTempDir();
    if (tempDir.empty()) return std::string();
    g_tempPaths.push_back(tempDir);
    const std::string iso = ExtractRawCdToIso(inputPath, tempDir);
    if (iso.empty())
      return ExtractIsoBootAndArmDataReads(inputPath, tempDir);
    g_tempPaths.push_back(iso);
    return ExtractIsoBootAndArmDataReads(iso.c_str(), tempDir);
  }

  // ISO and ZIP are read in-process on every platform: the ISO9660 reader, and miniz
  if (IsIsoPath(input) || IsZipPath(input)) {
    const std::string tempDir = MakeTempDir();
    if (tempDir.empty()) return std::string();
    g_tempPaths.push_back(tempDir);

    std::string result;
    if (IsIsoPath(input)) {
      result = ExtractIsoBootAndArmDataReads(inputPath, tempDir);
    } else {
      std::string boot, innerIso;
      if (ExtractZipBootOrIso(inputPath, tempDir, boot, innerIso)) {
        if (!boot.empty())
          result = boot;
        else if (!innerIso.empty()) {
          g_tempPaths.push_back(innerIso); // make sure the extracted inner ISO gets cleaned up
          result = ExtractIsoBootAndArmDataReads(innerIso.c_str(), tempDir);
        }
      }
    }
#if defined(_WIN32) || defined(NUANCE_NO_SUBPROCESS)
    return result;
#else
    // What the in-process readers cannot open - a UDF-only disc image, a zip
    // method miniz lacks - may still mount with the external tools.
    if (!result.empty())
      return result;
    return MountAndFind(inputPath);
#endif
  }

#if defined(_WIN32) || defined(NUANCE_NO_SUBPROCESS)
  return input; // pass through
#else
  if (IsOtherArchivePath(input))
    return MountAndFind(inputPath);
  return input;
#endif
}

void CleanupArchives()
{
#ifdef _WIN32
  for (auto it = g_tempPaths.rbegin(); it != g_tempPaths.rend(); ++it) {
    // SHFileOperationA needs a double-NUL-terminated source string.
    char from[MAX_PATH + 2] = {};
    strncpy(from, it->c_str(), MAX_PATH);
    SHFILEOPSTRUCTA op = {};
    op.wFunc  = FO_DELETE;
    op.pFrom  = from;
    op.fFlags = FOF_NO_UI;
    SHFileOperationA(&op);
  }
  g_tempPaths.clear();
#elif defined(NUANCE_NO_SUBPROCESS)
  // Nothing is ever mounted here - see MountPath above - so there is only what
  // the in-process extractors wrote, and removing that needs no shell.
  for (auto& d : g_tempPaths) {
    nftw(d.c_str(),
         [](const char* p, const struct stat*, int, struct FTW*) { return remove(p); },
         8, FTW_DEPTH | FTW_PHYS); // depth-first, so a directory goes after what is in it
  }
  g_tempPaths.clear();
#else
  for (auto it = g_tempMounts.rbegin(); it != g_tempMounts.rend(); ++it) {
    const std::string cmd = "fusermount -uz \"" + *it + "\" 2>/dev/null";
    system(cmd.c_str());
    rmdir(it->c_str());
  }
  g_tempMounts.clear();
  for (auto& d : g_tempPaths) {
    const std::string cmd = "rm -rf \"" + d + "\" 2>/dev/null";
    system(cmd.c_str());
  }
  g_tempPaths.clear();
#endif
}

// A disc image of a folder: programs that read the disc through the CD drive with their own MPE
// driver and ISO9660 reader (not through the BIOS file calls) need one when started from a folder

namespace {

struct IsoNode {
  std::string name;      // name on the disc: upper case, ";1" after a file name
  std::string path;      // host path
  bool bDir = false;
  uint64_t size = 0;     // file size, or the size of the directory's extent
  uint32_t lba = 0;
  uint32_t number = 0;   // directory number in the path table (the root is 1)
  uint32_t parent = 0;   // number of the parent directory
  std::vector<IsoNode> children;
};

constexpr uint32_t ISO_SECTOR = 2048;
constexpr uint64_t ISO_MAX_BYTES = 900ull * 1024 * 1024; // more than any CD holds
constexpr int ISO_MAX_DEPTH = 8;

std::string IsoName(const std::string& name, const bool bDir)
{
  std::string s;
  for (const char c : name)
    s += (char)toupper((unsigned char)c);
  return bDir ? s : s + ";1";
}

uint32_t IsoRecordLength(const size_t nameLength)
{
  return (uint32_t)(33 + nameLength + ((nameLength & 1) ? 0 : 1));
}

// the folder's files and directories, sorted by name; adds the file sizes in whole sectors to total
bool IsoScan(IsoNode& dir, const int depth, uint64_t& total)
{
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  const HANDLE h = FindFirstFileA((dir.path + "\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    const std::string name = fd.cFileName;
    if (name == "." || name == ".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
      continue;
    IsoNode n;
    n.path = dir.path + PATH_SEP + name;
    n.bDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    n.size = n.bDir ? 0 : (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
    n.name = IsoName(name, n.bDir);
    dir.children.push_back(n);
  } while (FindNextFileA(h, &fd));
  FindClose(h);
#else
  DIR* const d = opendir(dir.path.c_str());
  if (!d) return false;
  while (const struct dirent* const e = readdir(d)) {
    const std::string name = e->d_name;
    if (name.empty() || name[0] == '.')
      continue;
    IsoNode n;
    n.path = dir.path + PATH_SEP + name;
    struct stat st;
    if (stat(n.path.c_str(), &st) != 0 || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)))
      continue;
    n.bDir = S_ISDIR(st.st_mode);
    n.size = n.bDir ? 0 : (uint64_t)st.st_size;
    n.name = IsoName(name, n.bDir);
    dir.children.push_back(n);
  }
  closedir(d);
#endif
  std::sort(dir.children.begin(), dir.children.end(), [](const IsoNode& a, const IsoNode& b) { return a.name < b.name; });
  for (IsoNode& c : dir.children) {
    if (c.bDir) {
      if (depth < ISO_MAX_DEPTH && !IsoScan(c, depth + 1, total))
        return false;
    }
    else {
      if (c.size >= 0xFFFFFFFFull) return false;
      total += (c.size + ISO_SECTOR - 1) / ISO_SECTOR * ISO_SECTOR;
      if (total > ISO_MAX_BYTES) return false;
    }
  }
  return true;
}

void Put16(uint8_t* const p, const uint32_t v, const bool bBig)
{
  p[0] = (uint8_t)(bBig ? v >> 8 : v);
  p[1] = (uint8_t)(bBig ? v : v >> 8);
}

void Put32(uint8_t* const p, const uint32_t v, const bool bBig)
{
  for (int i = 0; i < 4; i++)
    p[i] = (uint8_t)(v >> (bBig ? (24 - 8 * i) : (8 * i)));
}

void PutBoth16(uint8_t* const p, const uint32_t v) { Put16(p, v, false); Put16(p + 2, v, true); }
void PutBoth32(uint8_t* const p, const uint32_t v) { Put32(p, v, false); Put32(p + 4, v, true); }

// a directory record at p; returns its length
uint32_t IsoRecord(uint8_t* const p, const std::string& name, const uint32_t lba, const uint32_t size, const bool bDir)
{
  const uint32_t length = IsoRecordLength(name.size());
  memset(p, 0, length);
  p[0] = (uint8_t)length;
  PutBoth32(p + 2, lba);
  PutBoth32(p + 10, size);
  const time_t now = time(nullptr);
  const struct tm* const t = gmtime(&now);
  if (t) {
    p[18] = (uint8_t)t->tm_year; p[19] = (uint8_t)(t->tm_mon + 1); p[20] = (uint8_t)t->tm_mday;
    p[21] = (uint8_t)t->tm_hour; p[22] = (uint8_t)t->tm_min; p[23] = (uint8_t)t->tm_sec;
  }
  p[25] = bDir ? 2 : 0;
  PutBoth16(p + 28, 1);
  p[32] = (uint8_t)name.size();
  memcpy(p + 33, name.data(), name.size());
  return length;
}

// size of a directory's extent: records don't cross a sector boundary
uint32_t IsoDirSize(const IsoNode& dir)
{
  uint32_t sectors = 1, used = 2 * IsoRecordLength(1);
  for (const IsoNode& c : dir.children) {
    const uint32_t length = IsoRecordLength(c.name.size());
    if (used + length > ISO_SECTOR) { sectors++; used = 0; }
    used += length;
  }
  return sectors * ISO_SECTOR;
}

void IsoWriteDir(uint8_t* const p, const IsoNode& dir, const IsoNode& parent)
{
  uint32_t pos = 0;
  pos += IsoRecord(p + pos, std::string(1, '\0'), dir.lba, (uint32_t)dir.size, true);
  pos += IsoRecord(p + pos, std::string(1, '\1'), parent.lba, (uint32_t)parent.size, true);
  for (const IsoNode& c : dir.children) {
    const uint32_t length = IsoRecordLength(c.name.size());
    if ((pos % ISO_SECTOR) + length > ISO_SECTOR)
      pos = (pos / ISO_SECTOR + 1) * ISO_SECTOR;
    pos += IsoRecord(p + pos, c.name, c.lba, (uint32_t)c.size, c.bDir);
  }
}

} // anonymous namespace

std::string BuildIsoFromFolder(const std::string& folder)
{
  IsoNode root;
  root.path = folder;
  while (root.path.size() > 1 && (root.path.back() == '/' || root.path.back() == '\\'))
    root.path.pop_back();
  root.bDir = true;
  uint64_t fileBytes = 0;
  if (!IsoScan(root, 0, fileBytes)) {
    fprintf(stderr, "No disc image made of %s (unreadable, or more than a CD holds)\n", root.path.c_str());
    return std::string();
  }

  // directories in path table order (by level, then parent, then name), and their numbers
  std::vector<IsoNode*> dirs(1, &root);
  std::vector<const IsoNode*> parents(1, &root);
  root.number = root.parent = 1;
  for (size_t i = 0; i < dirs.size(); i++)
    for (IsoNode& c : dirs[i]->children)
      if (c.bDir) {
        c.number = (uint32_t)dirs.size() + 1;
        c.parent = dirs[i]->number;
        dirs.push_back(&c);
        parents.push_back(dirs[i]);
      }
  uint32_t pathTableSize = 0;
  for (const IsoNode* const d : dirs) {
    const size_t n = (d == &root) ? 1 : d->name.size();
    pathTableSize += (uint32_t)(8 + n + (n & 1));
  }

  // layout: volume descriptors at 16 and 17, the path tables (little-endian, then big-endian),
  // the directories, then the files
  const uint32_t pathTableSectors = (pathTableSize + ISO_SECTOR - 1) / ISO_SECTOR;
  uint32_t lba = 18 + 2 * pathTableSectors;
  for (IsoNode* const d : dirs) {
    d->size = IsoDirSize(*d);
    d->lba = lba;
    lba += (uint32_t)(d->size / ISO_SECTOR);
  }
  const uint32_t headSectors = lba;
  std::vector<IsoNode*> files;
  for (IsoNode* const d : dirs)
    for (IsoNode& c : d->children)
      if (!c.bDir) {
        c.lba = lba;
        lba += (uint32_t)((c.size + ISO_SECTOR - 1) / ISO_SECTOR);
        files.push_back(&c);
      }
  const uint32_t totalSectors = lba;

  std::vector<uint8_t> head((size_t)headSectors * ISO_SECTOR, 0);
  uint8_t* const pvd = &head[16 * ISO_SECTOR];
  memcpy(pvd, "\1CD001\1", 7);
  memset(pvd + 8, ' ', 64);
  memcpy(pvd + 40, "NUON", 4);
  PutBoth32(pvd + 80, totalSectors);
  PutBoth16(pvd + 120, 1);
  PutBoth16(pvd + 124, 1);
  PutBoth16(pvd + 128, ISO_SECTOR);
  PutBoth32(pvd + 132, pathTableSize);
  Put32(pvd + 140, 18, false);
  Put32(pvd + 148, 18 + pathTableSectors, true);
  IsoRecord(pvd + 156, std::string(1, '\0'), root.lba, (uint32_t)root.size, true);
  memset(pvd + 190, ' ', 813 - 190);
  for (int i = 0; i < 4; i++)
    memcpy(pvd + 813 + 17 * i, "0000000000000000", 16);
  pvd[881] = 1;
  memcpy(&head[17 * ISO_SECTOR], "\377CD001\1", 7);
  for (int big = 0; big < 2; big++) {
    uint8_t* p = &head[(18 + big * pathTableSectors) * ISO_SECTOR];
    for (const IsoNode* const d : dirs) {
      const std::string name = (d == &root) ? std::string(1, '\0') : d->name;
      p[0] = (uint8_t)name.size();
      Put32(p + 2, d->lba, big != 0);
      Put16(p + 6, d->parent, big != 0);
      memcpy(p + 8, name.data(), name.size());
      p += 8 + name.size() + (name.size() & 1);
    }
  }
  for (size_t i = 0; i < dirs.size(); i++)
    IsoWriteDir(&head[(size_t)dirs[i]->lba * ISO_SECTOR], *dirs[i], *parents[i]);

  const std::string tempDir = MakeTempDir();
  if (tempDir.empty()) return std::string();
  g_tempPaths.push_back(tempDir);
  const std::string isoPath = tempDir + PATH_SEP + "folder.iso";
  FILE* const out = fopen(isoPath.c_str(), "wb");
  if (!out) return std::string();
  bool bOK = fwrite(head.data(), 1, head.size(), out) == head.size();
  std::vector<uint8_t> buf(64 * ISO_SECTOR);
  for (const IsoNode* const f : files) {
    FILE* const in = fopen(f->path.c_str(), "rb");
    uint64_t left = (f->size + ISO_SECTOR - 1) / ISO_SECTOR * ISO_SECTOR;
    while (bOK && left) {
      const size_t n = (size_t)((left < buf.size()) ? left : buf.size());
      memset(buf.data(), 0, n);
      if (in) fread(buf.data(), 1, n, in); // a file that can't be read is left as zeros
      bOK = fwrite(buf.data(), 1, n, out) == n;
      left -= n;
    }
    if (in) fclose(in);
  }
  if (fclose(out) != 0 || !bOK) {
    remove(isoPath.c_str());
    return std::string();
  }
  return isoPath;
}
