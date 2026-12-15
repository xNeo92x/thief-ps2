// PS2 movie player placeholder.  The desktop player decodes the original
// AVIs with FFmpeg, which is far too heavy for the EE.  The plan
// (docs/ps2-port.md, P5) is to pre-transcode the cutscenes to MPEG-2 .PSS
// and decode them on the IPU.  Until then Open() fails, which makes the game
// skip the cutscene exactly as it does when a movie file is missing.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <cstdio>

#include <aggmemb.h>
#include <appagg.h>
#include <movieapi.h>

class cPs2MoviePlayer final : public IMoviePlayer1
{
   DECLARE_SIMPLE_AGGREGATION(cPs2MoviePlayer);

public:
   explicit cPs2MoviePlayer(IUnknown *outer)
   {
      INIT_AGGREGATION_1(outer, IID_IMoviePlayer1, this, kPriorityLibrary, nullptr);
   }

   STDMETHOD_(BOOL, Open)(const char *name, int, int, int, int) override
   {
      std::printf("[ps2] movie %s skipped (IPU player not implemented yet)\n",
                  name ? name : "");
      return FALSE;
   }
   STDMETHOD_(void, Close)() override {}
   STDMETHOD_(BOOL, CanPlay)() override { return FALSE; }
   STDMETHOD_(BOOL, Play)(int) override { return FALSE; }
   STDMETHOD_(BOOL, Pause)() override { return FALSE; }
   STDMETHOD_(BOOL, Stop)() override { return TRUE; }
   STDMETHOD_(BOOL, GetVolume)(long *volume) override
   { if (volume) *volume = m_volume; return volume != nullptr; }
   STDMETHOD_(BOOL, SetVolume)(long volume) override { m_volume = volume; return TRUE; }
   STDMETHOD_(eMP1State, GetState)() override { return kMP1NothingOpen; }
   STDMETHOD_(void, SetTermKeys)(char *) override {}

private:
   long m_volume{};
};

IMPLEMENT_SIMPLE_AGGREGATION_SELF_DELETE(cPs2MoviePlayer);

extern "C" bool DarkMoviePlaybackActive(void) { return false; }

extern "C" tResult LGAPI _MoviePlayerCreate(REFIID, void **player,
    IUnknown *outer, REFCLSID, unsigned)
{
   if (!outer)
      return E_INVALIDARG;
   auto *created = new cPs2MoviePlayer(outer);
   if (player)
      *player = created;
   return created ? S_OK : E_FAIL;
}

#endif
