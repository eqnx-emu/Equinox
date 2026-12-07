//
//  room_details.hpp
//  Equinox
//
//  The right side of a room: what is known about the selected row. Pictures,
//  a line of facts, a text that the right stick scrolls, and what is going on.
//

#pragma once

#include "image_decode.hpp"

#include <borealis.hpp>

#include <functional>
#include <string>
#include <vector>

struct RoomInfo {
    std::string cover;               // a file, or empty
    std::function<std::string()> readCover; // the cover is not a file: this reads it, off the UI thread
    bool cutOut = false;             // the cover has no background: alone, on no card
    std::vector<std::string> shots;  // screenshots, one after the other
    bool pixels = false;             // keep the shots' pixels sharp
    std::string placeholder;         // on a plain card when there is no picture
    bool coming = false;             // a picture is on its way: "Loading…" where it will stand, not the plain card
    std::string big;                 // a figure instead of pictures: "61%"
    float progress = -1;             // a bar under the figure, or none
    std::vector<float> graph;        // a line under the bar: samples, oldest first
    std::string graphPeak;           // what its highest sample is: "5,2 MB/s"
    std::string facts;               // "1995  ·  RPG  ·  Square"
    std::string text;
    std::string note;                // on the floor: downloading, failed...
};

class RoomDetails : public brls::View {
  public:
    RoomDetails();
    ~RoomDetails() override;

    // fresh: another row, so it comes in again and the text goes to its top.
    void show(const RoomInfo& info, bool fresh);
    void clear() { show({}, true); }

    // Where the text ends. The room's is over the hints; a sheet with more room below moves it.
    float textBottom = 590;
    // A finger on the text: false when it all fits, and there is nothing to move.
    bool scrollBy(float by);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;
    // Only the pictures take a touch: elsewhere it goes to the room below.
    brls::View* hitTest(brls::Point point) override;
    // Opens the picture under point (ImageViewer), in the space of the last draw(): a view that draws the
    // details itself, smaller, brings the touch back to that space. False: no picture there.
    bool openPictureAt(brls::Point point);

  private:
    struct Picture {
        std::string path;
        ImageTicket ticket = makeImageTicket();
        int texture = 0, width = 0, height = 0;
    };

    // Where the last frame drew each picture, in the view's space: a touch
    // there opens it large (ImageViewer).
    struct Shown {
        float x, y, w, h;
        const Picture* picture;
    };

    RoomInfo info;
    Picture cover, shot;
    std::vector<Shown> shown;
    size_t shotAt = 0;
    brls::Time shownAt = 0, shotSince = 0, lastFrame = 0;
    float scroll = 0, hidden = 0; // of the text: above its top, and what does not fit
    // The words of `info` as laid out: again only when show() brings other words.
    struct Laid {
        bool done = false;
        std::vector<std::string> facts, placeholder;
        float placeholderSize = 0, textHeight = 0, bigSize = 0;
        std::string note;
    } laid;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    void load(Picture& picture, const std::string& path, int flags, float width = 0,
              const std::function<std::string()>& read = nullptr);
    void drop(Picture& picture);
    static void release(int texture);
    void nextShot();
};
