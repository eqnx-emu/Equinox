//
//  WebApi.hpp
//  Equinox
//
//  The routes of the browser manager, over what the app gives it (Backend):
//  the page, the PIN login, settings, installed games, save backups, removal
//  and uploads to install. The checks every request passes (address, Host,
//  session, the header only our page sends) are here. Runs on the server
//  thread.
//

#pragma once

#include "HttpServer.hpp"
#include "WebAuth.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace web {

class Backend {
  public:
    virtual ~Backend() = default;

    // A file of the page (index.html, app.js, style.css), or empty.
    virtual std::string asset(const std::string& name) = 0;
    // The page's texts in the console's language: a JSON object.
    virtual std::string strings() = 0;
    // {"version": ..., "console": ...}
    virtual std::string about() = 0;

    // {"groups":[...], "fields":[...]}: values, labels and limits.
    virtual std::string settings() = 0;
    // A JSON object of new values. False: `error` says why, nothing changed.
    virtual bool applySettings(const std::string& json, std::string& result, std::string& error) = 0;

    // [{"id":"0100…","title":…}, …], or empty when the console could not say.
    virtual std::string games() = 0;
    virtual std::string icon(uint64_t id) = 0;  // JPEG or empty
    // The base game, its update and its DLC, one by one.
    virtual std::string contents(uint64_t id) = 0;
    // `content` 0: the whole game. Else the title ID of an update or a DLC.
    virtual bool remove(uint64_t id, uint64_t content, std::string& error) = 0;

    // How many saves (one per user, and the console's) a backup would hold.
    virtual size_t saveCount(std::optional<uint64_t> id) = 0;
    // A zip of the saves of `id`, or of every game with `all`. Null: `error`.
    virtual std::function<long(char*, size_t)> saves(std::optional<uint64_t> id, std::string& name,
                                                     std::string& error) = 0;

    // Where uploads wait for the installer, and the space on it.
    virtual std::string uploadFolder() = 0;
    virtual bool freeSpace(const std::string& where, uint64_t& bytes) = 0;  // "temp", "sd", "nand"
    // Hands the packages to the installer, ordered base, update, DLC.
    virtual bool install(const std::string& id, const std::string& name, std::vector<std::string> paths,
                         const std::string& target, std::string& error) = 0;
    virtual void cancelInstall(const std::string& id) = 0;
    // The installer's queue: [{"id":…, "state":…, "done":…, "total":…}]
    virtual std::string installs() = 0;

    // "My library": the addresses of its catalog and of its statistics, empty
    // when not set, and the limit of its "hide games with up to N sources"
    // (0: off).
    struct Library {
        std::string url, statsUrl;
        int hideFew = 0;
    };
    struct LibraryChange {
        std::optional<std::string> url, statsUrl;
        std::optional<int> hideFew;
    };
    // False: the console did not answer.
    virtual bool library(Library& now) = 0;
    // Saves what is given, already checked: the addresses as the console's
    // keyboard checks them (library::typedUrl), the limit in its range; the
    // rest stays. False: `error` says why ("busy" when the console did not answer).
    virtual bool setLibrary(const LibraryChange& change, std::string& error) = 0;

    // "My library": the file sources, the Tinfoil-style index addresses the
    // library reads. `id` is library::files::sourceIdOf of the address; the API
    // redacts the address. False: the console did not answer.
    struct FileSource {
        std::string id, address;
    };
    virtual bool fileSources(std::vector<FileSource>& now) = 0;
    // `url` is already checked (library::typedUrl). `error`: "limit", "duplicate",
    // "not_saved" or "busy".
    virtual bool addFileSource(const std::string& url, std::string& error) = 0;
    // `error`: "not_found", "not_saved" or "busy".
    virtual bool removeFileSource(const std::string& id, std::string& error) = 0;

    // For the console screen: what was done last.
    virtual void did(const std::string& action) = 0;
};

class WebApi : public HttpHandler {
  public:
    // Headroom kept on the card besides the files.
    static constexpr uint64_t kSpaceMargin = 256ull * 1024 * 1024;
    static constexpr size_t kMaxFilesInBatch = 32;
    static constexpr uint64_t kMaxUpload = 64ull * 1024 * 1024 * 1024;
    // A file bigger than FAT32 takes is kept as a folder of parts "00", "01"...
    // of this size, as the torrent storage does; the installer reads both.
    static constexpr uint64_t kPartSize = 0xFFFF0000ull;
    uint64_t partSize = kPartSize;  // smaller in tests

    WebApi(Backend& backend, WebAuth& auth);
    ~WebApi() override;

    HttpReply handle(const HttpRequest& request) override;
    std::unique_ptr<BodySink> sink(const HttpRequest& request, HttpReply& refused) override;

    // A name an upload may have: a .nsp or .nsz, no folder in it.
    static bool uploadName(const std::string& name);

    // Upload progress for the page: bytes in, per batch.
    struct Batch {
        std::string id, target, name;
        std::vector<std::pair<std::string, uint64_t>> files;  // as announced
        std::map<std::string, uint64_t> received;             // whole files
        std::string receiving;                                // the one coming in
        uint64_t receivingBytes = 0;
        bool submitted = false;
    };
    std::vector<Batch> batches() const;
    // Drops the folders of batches never submitted.
    void dropUnsubmitted();
    // The installer is done with a batch (installed or removed).
    void forget(const std::string& id);

  private:
    friend class UploadSink;
    HttpReply serve(const HttpRequest& request);
    HttpReply route(const HttpRequest& request);
    HttpReply login(const HttpRequest& request);
    HttpReply begin(const HttpRequest& request);
    HttpReply submit(const std::string& id, const HttpRequest& request);
    HttpReply cancel(const std::string& id);
    HttpReply uploads();
    HttpReply library(const HttpRequest& request);
    HttpReply libraryFiles(const HttpRequest& request);
    std::string folderOf(const std::string& id) const;
    // Checks on the way in. Empty: go on.
    std::optional<HttpReply> gate(const HttpRequest& request, bool& authorized);

    Backend& backend_;
    WebAuth& auth_;
    mutable std::mutex mutex_;
    std::map<std::string, Batch> batches_;
    unsigned nextBatch_ = 1;
};

// "0100000000010000" -> id; false when it is not 16 hex digits.
bool parseTitleId(const std::string& text, uint64_t& id);
std::string titleIdText(uint64_t id);
std::string jsonString(const std::string& text);

}  // namespace web
