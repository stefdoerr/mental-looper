#pragma once
// The File knob's list (trim design, "Loading a file"): the WAV files under the user's Audio Loops folder and its
// subfolders, without Mental Looper's own slot folders, sorted by path ignoring case, at most 999. Worker thread only.
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>
#include "pieces/PieceFile.hpp"
#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace ouro { namespace pieces {

inline std::string audioFilesDir() {              // <user files>/Audio Loops: the folder piecesDir() is in
    const std::string p = piecesDir();
    const size_t s = p.rfind('/');
    return s == std::string::npos ? std::string() : p.substr(0, s);
}

inline std::vector<std::string> scanAudioFiles(const std::string& root, const std::string& skip, size_t most = 999) {
    std::vector<std::string> out;
#ifndef _WIN32
    const auto lower = [](std::string s) { for (char& c : s) c = char(std::tolower((unsigned char)c)); return s; };
    struct Walk {
        static void dir(const std::string& d, const std::string& skip, int depth, std::vector<std::string>& out,
                        std::string (*low)(std::string)) {
            if (d == skip || depth > 8) return;                     // no endless walk through linked folders
            DIR* h = opendir(d.c_str());
            if (!h) return;
            while (const dirent* e = readdir(h)) {
                const std::string n = e->d_name;
                if (n == "." || n == "..") continue;
                const std::string p = d + "/" + n;
                struct stat st;
                if (stat(p.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) dir(p, skip, depth + 1, out, low);
                else if (S_ISREG(st.st_mode) && n.size() > 4 && low(n.substr(n.size() - 4)) == ".wav") out.push_back(p);
            }
            closedir(h);
        }
    };
    Walk::dir(root, skip, 0, out, +lower);
    std::sort(out.begin(), out.end(), [&](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
    if (out.size() > most) out.resize(most);
#else
    (void)root; (void)skip; (void)most;
#endif
    return out;
}

} }
