/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/ui/buttpanl.cpp,v 1.12 1999/05/27 12:55:54 mahk Exp $
#include <buttpanl.h>
#include <string.h>
#include <uiloop.h>
#include <loopapi.h>
#include <appagg.h>
#include <loopmsg.h>
#include <uigame.h>
#include <scrnmode.h>
#include <palmgr.h>
#include <config.h>
#include <cfgdbg.h>
#ifdef DARK_PLATFORM_PS2
#include <math.h>
#include <gamepad.h>
#include <mouse.h>
#include <cursors.h>
#include <tmdecl.h>
#include <uibutton.h>
#endif

// must be last header
#include <dbmem.h>


//////////////////////////////////////////////////////////////
//
// IMPLEMENTATION: cModalButtonPanel::cClient
//

cModalButtonPanel::cClient::cClient(const sLoopClientDesc* desc, cModalButtonPanel* panel)
   :mpPanel(panel),
    mActive(FALSE)
#ifdef DARK_PLATFORM_PS2
    , mPadDir(0), mPadRepeatAt(0), mPadCursorHidden(FALSE)
#endif
{
   // for now, just use the client desc provided
   // @TODO: copy the desc, adding bits & constraints we need
   mpDesc = desc; 
   memset(&mButtonList,0,sizeof(mButtonList)); 
}

cModalButtonPanel::cClient::~cClient()
{
}

////////////////////////////////////////

STDMETHODIMP_(eLoopMessageResult) cModalButtonPanel::cClient::ReceiveMessage(eLoopMessage msg, tLoopMessageData data) 
{
   LoopMsg info; 
   info.raw = data; 

   switch (msg)
   {
      case kMsgEnterMode:
      case kMsgResumeMode:
         mpPanel->mpClient = this; 
         if (!mActive)
            SetupUI(); 
         mActive = TRUE; 
         mpPanel->OnLoopMsg(msg,data); 
         break; 

      case kMsgExitMode:
      case kMsgSuspendMode:
         mpPanel->OnLoopMsg(msg,data); 
         if (mActive)
            CleanupUI(); 
         mActive = FALSE; 
         break; 

      default:
#ifdef DARK_PLATFORM_PS2
         if (msg == kMsgNormalFrame && mActive)
            PadNavFrame();
#endif
         mpPanel->OnLoopMsg(msg,data); 
         break; 
   }   

   return kLoopDispatchContinue; 
}

#ifdef DARK_PLATFORM_PS2
enum { kPadUp = 1, kPadDown, kPadLeft, kPadRight };

void cModalButtonPanel::cClient::PadSetCursorHidden(BOOL hidden)
{
   if (hidden == mPadCursorHidden)
      return;
   if (hidden)
      uiHideMouse(NULL);
   else
      uiShowMouse(NULL);
   mPadCursorHidden = hidden;
}

static void PadWarpTo(const Rect &r)
{
   mouse_put_xy((short)((r.ul.x + r.lr.x) / 2), (short)((r.ul.y + r.lr.y) / 2));
}

static int PadTopLeft(const Rect *rects, int n)
{
   int best = 0;
   for (int i = 1; i < n; ++i)
      if (rects[i].ul.y < rects[best].ul.y ||
          (rects[i].ul.y == rects[best].ul.y && rects[i].ul.x < rects[best].ul.x))
         best = i;
   return best;
}

void cModalButtonPanel::cClient::PadSelect(int button)
{
   (void)button;
   // Start on the top-left button of everything on screen.
   Rect rects[128];
   const int n = ButtonListNavTargets(rects, 128);
   if (n > 0)
      PadWarpTo(rects[PadTopLeft(rects, n)]);
}

void cModalButtonPanel::cClient::PadNavFrame()
{
   const sGamepadState *pad = GamepadGetState(GamepadGetActiveIndex());
   if (!pad || !pad->connected)
      return;

   // The right stick still moves the cursor freely (sliders, lists); show it
   // while it is used, hide it again on the next button step.
   if (fabs(pad->right_x) > 0.3f || fabs(pad->right_y) > 0.3f)
      PadSetCursorHidden(FALSE);

   int dir = 0;
   if (pad->buttons & (1u << kGamepadButtonDpadUp)) dir = kPadUp;
   else if (pad->buttons & (1u << kGamepadButtonDpadDown)) dir = kPadDown;
   else if (pad->buttons & (1u << kGamepadButtonDpadLeft)) dir = kPadLeft;
   else if (pad->buttons & (1u << kGamepadButtonDpadRight)) dir = kPadRight;
   else if (fabs(pad->left_y) >= fabs(pad->left_x))
   {
      if (pad->left_y > 0.5f) dir = kPadUp;
      else if (pad->left_y < -0.5f) dir = kPadDown;
   }
   else
   {
      if (pad->left_x < -0.5f) dir = kPadLeft;
      else if (pad->left_x > 0.5f) dir = kPadRight;
   }

   const long now = tm_get_millisec();
   if (!dir || (dir == mPadDir && now < mPadRepeatAt))
   {
      if (!dir) mPadDir = 0;
      return;
   }
   mPadRepeatAt = now + (dir == mPadDir ? 150 : 400);
   mPadDir = dir;
   PadSetCursorHidden(TRUE);

   // Every button on screen: the panel's own list, tabs and sub-panels.
   Rect rects[128];
   const int n = ButtonListNavTargets(rects, 128);
   if (n <= 0)
      return;
   short mx, my;
   mouse_get_xy(&mx, &my);
   int cur = -1;
   for (int i = 0; i < n && cur < 0; ++i)
      if (mx >= rects[i].ul.x && mx < rects[i].lr.x && my >= rects[i].ul.y && my < rects[i].lr.y)
         cur = i;
   if (cur < 0)
   {
      // Nothing selected yet: start at the top-left button.
      PadWarpTo(rects[PadTopLeft(rects, n)]);
      return;
   }

   const int cx = (rects[cur].ul.x + rects[cur].lr.x) / 2;
   const int cy = (rects[cur].ul.y + rects[cur].lr.y) / 2;
   const bool vertical = dir == kPadUp || dir == kPadDown;
   const int sign = (dir == kPadUp || dir == kPadLeft) ? -1 : 1;
   int best = -1, bestScore = 0, wrap = -1, wrapScore = 0;
   for (int i = 0; i < n; ++i)
   {
      if (i == cur) continue;
      const int dx = (rects[i].ul.x + rects[i].lr.x) / 2 - cx;
      const int dy = (rects[i].ul.y + rects[i].lr.y) / 2 - cy;
      const int along = (vertical ? dy : dx) * sign;
      const int across = abs(vertical ? dx : dy);
      if (along > 2)
      {
         // Prefer the closest button in that direction, staying in line.
         const int score = along + 2 * across;
         if (best < 0 || score < bestScore) { best = i; bestScore = score; }
      }
      else if (vertical && along < -2)
      {
         // Up/down wrap around to the far end of the menu.
         const int score = along + 2 * across;   // most negative along first
         if (wrap < 0 || score < wrapScore) { wrap = i; wrapScore = score; }
      }
   }
   if (best < 0) best = wrap;
   if (best >= 0)
      PadWarpTo(rects[best]);
}
#endif

////////////////////////////////////////

bool cModalButtonPanel::cClient::BListCB(ushort action, int button, void* data, LGadBox* blist)
{
   cClient* us = (cClient*)data; 

   us->mpPanel->OnButtonList(action,button); 
   return FALSE; 
}

////////////////////////////////////////



void cModalButtonPanel::cClient::SetupUI()
{
   ConfigSpew("panel_spew",("Panel setup\n")); 
   uiGameStyleSetup(); 
   mpPanel->InitUI(); 

   
   mpCursorImg = mpPanel->CursorImage(); 

   grs_bitmap* bm = (mpCursorImg) ? (grs_bitmap*)mpCursorImg->Lock() : NULL;

   if (bm)
   {
      sScrnMode mode;
      ScrnModeGet(&mode); 

      mPaletteIdx = -1; 
      if (mode.bitdepth == 16) // cursor is in its own palette
      {
         ConfigSpew("panel_spew",("We love to palettize \n")); 

         IDataSource* palres = mpPanel->CursorPalette(); 
         if (palres)
         {
            mPaletteIdx = palmgr_alloc_pal((uchar*)palres->Lock()); 
            bm->align = mPaletteIdx; 

            ConfigSpew("panel_spew",("PaletteIdx = %d\n",mPaletteIdx)); 


            palres->Unlock(); 
            palres->Release(); 
         }
      }

   // @TODO: hot spot other than 0,0!
      Point hotspot = MakePoint(0,0); 
      uiMakeBitmapCursor(&mCursor,bm,hotspot); 

      uiSetGlobalDefaultCursor(&mCursor); 
   }
   else SafeRelease(mpCursorImg); 
   
   cRectArray& rects = mpPanel->Rects(); 
   cElemArray& elems = mpPanel->Elems(); 
   
   int n = mpPanel->NumButtons(); 
   Assert_(rects.Size() >= n); 
   Assert_(elems.Size() >= n); 
   
   if (n > 0)
   {
      LGadButtonListDesc desc = { n, rects.AsPointer(), elems.AsPointer(), BListCB, 0, 0 }; 
      memset(&mButtonList,0,sizeof(mButtonList)); 
      LGadCreateButtonListDesc(&mButtonList,LGadCurrentRoot(),&desc); 
      LGadBoxSetUserData(VB(&mButtonList),this); 

      int flags = LGadBoxFlags(&mButtonList); 
      LGadBoxSetFlags(&mButtonList, flags | BOXFLAG_CLEAR); 
      LGadDrawBox(VB(&mButtonList),NULL); 
   }
#ifdef DARK_PLATFORM_PS2
   // Menus are driven by the pad: no visible cursor, top-left button selected.
   mPadDir = 0;
   PadSetCursorHidden(TRUE);
   PadSelect(0);
#endif
}

////////////////////////////////////////

void cModalButtonPanel::cClient::CleanupUI()
{
   ConfigSpew("panel_spew",("Panel cleanup\n")); 
#ifdef DARK_PLATFORM_PS2
   PadSetCursorHidden(FALSE);
#endif

   if (mpPanel->NumButtons() > 0)
   {
      LGadDestroyButtonList(&mButtonList);
      memset(&mButtonList,0,sizeof(mButtonList)); 
   }
   uiSetGlobalDefaultCursor(NULL); 
   if (mpCursorImg)
   {
      mpCursorImg->Unlock(); 
      mpCursorImg->Release(); 
   }
   if (mPaletteIdx >= 0)
      palmgr_release_slot(mPaletteIdx); 
   mPaletteIdx = -1; 

   mpPanel->TermUI(); 
   uiGameStyleCleanup(); 

}

////////////////////////////////////////

ILoopClient* cModalButtonPanel::cClient::FactoryFunc(sLoopClientDesc* desc, tLoopClientData data)
{
   return new cClient(desc,(cModalButtonPanel*)data); 
}

//////////////////////////////////////////////////////////////
//
// IMPLEMENTATION: cModalButtonPanel
//


cModalButtonPanel::cModalButtonPanel(const sPanelModeDesc& mdesc, sLoopClientDesc* lcdesc)
   :mFactoryHandle(-1)
{
   
   // stuff the relevant fields of the client desc 
   lcdesc->factoryType = kLCF_Callback;
   lcdesc->factory.pfnFactory = cClient::FactoryFunc;

   // we always install the client handler 
   const sLoopClientDesc* descs[] = { lcdesc, NULL}; 
   cAutoIPtr<ILoopClientFactory> factory ( CreateLoopFactory(descs) );
   AutoAppIPtr_(LoopManager,pLoopMan); 
   pLoopMan->AddClientFactory(factory,&mFactoryHandle); 

   // create the panel mode
   mpPanelMode = CreatePanelMode(&mdesc);

   // set the params for this mode to point at me
   sLoopModeInitParm client_parm[] = 
   {
      { lcdesc->pID, (tLoopClientData)this },
      { NULL }, 
   };

   mpPanelMode->SetParams(client_parm); 
   
}


cModalButtonPanel::~cModalButtonPanel()
{
   if (mFactoryHandle != -1)
   {
      AutoAppIPtr_(LoopManager,pLoopMan); 
      pLoopMan->RemoveClientFactory(mFactoryHandle); 
   }

   SafeRelease(mpPanelMode);
}

