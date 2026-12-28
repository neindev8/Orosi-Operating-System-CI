/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS Win32k subsystem
 * PURPOSE:          Layered window support
 * FILE:             win32ss/user/ntuser/layered.c
 * PROGRAMER:
 */

#include <win32k.h>
DBG_DEFAULT_CHANNEL(UserMisc);


typedef struct _LRD_PROP
{ 
   COLORREF Key;
   BYTE     Alpha;
   BYTE     is_Layered;
   BYTE     PixelAlpha;
   BYTE     UpdateLayered;
   BYTE     InputTransparent;
   DWORD    Flags;
   PBYTE    HitMask;    /* UpdateLayeredWindow content: one bit per pixel, set where input passes through */
   LONG     MaskWidth;
   LONG     MaskHeight;
} LRD_PROP, *PLRD_PROP;

static VOID
IntLayeredFreeHitMask(PLRD_PROP pLrdProp)
{
   if (pLrdProp->HitMask)
      ExFreePoolWithTag(pLrdProp->HitMask, USERTAG_REDIRECT);
   pLrdProp->HitMask = NULL;
   pLrdProp->MaskWidth = 0;
   pLrdProp->MaskHeight = 0;
}

static PLRD_PROP
IntGetLayeredProp(PWND pWnd, BOOL Create)
{
   PLRD_PROP pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);

   if (pLrdProp || !Create)
      return pLrdProp;
   pLrdProp = ExAllocatePoolWithTag(PagedPool, sizeof(LRD_PROP), USERTAG_REDIRECT);
   if (!pLrdProp)
      return NULL;
   RtlZeroMemory(pLrdProp, sizeof(*pLrdProp));
   if (!UserSetProp(pWnd,
                    AtomLayer,
                    (HANDLE)pLrdProp,
                    TRUE))
   {
      ExFreePoolWithTag(pLrdProp, USERTAG_REDIRECT);
      return NULL;
   }
   return pLrdProp;
}

BOOL FASTCALL
IntLayeredIsInputTransparent(PWND pWnd)
{
   PLRD_PROP pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);

   return pLrdProp && pLrdProp->InputTransparent;
}

/* A SetLayeredWindowAttributes color key: the window draws into its redirection surface, which has the
 * size of the window (in logical pixels under DPI virtualization). Without one input is not affected. */
static BOOL
IntLayeredIsKeyPixel(PWND pWnd, COLORREF crKey, LONG x, LONG y)
{
   PSURFACE psurf = IntCompositionGetRedirectSurface(pWnd);
   SURFOBJ *pso;
   LONG Width, Height, dx, dy;
   ULONG Pixel, Key;
   BOOL Match = FALSE;

   if (!psurf)
      return FALSE;
   pso = &psurf->SurfObj;
   if (!pso->pvScan0 || pso->iBitmapFormat != BMF_32BPP || pso->sizlBitmap.cx <= 0 || pso->sizlBitmap.cy <= 0)
      return FALSE;

   Width = pWnd->rcWindow.right - pWnd->rcWindow.left;
   Height = pWnd->rcWindow.bottom - pWnd->rcWindow.top;
   dx = x - pWnd->rcWindow.left;
   dy = y - pWnd->rcWindow.top;
   if (Width <= 0 || Height <= 0 || dx < 0 || dy < 0 || dx >= Width || dy >= Height)
      return FALSE;
   if (Width != pso->sizlBitmap.cx)
      dx = (LONG)((LONGLONG)dx * pso->sizlBitmap.cx / Width);
   if (Height != pso->sizlBitmap.cy)
      dy = (LONG)((LONGLONG)dy * pso->sizlBitmap.cy / Height);
   if (dx >= pso->sizlBitmap.cx || dy >= pso->sizlBitmap.cy)
      return FALSE;

   Key = (GetRValue(crKey) << 16) | (GetGValue(crKey) << 8) | GetBValue(crKey);
   _SEH2_TRY
   {
      Pixel = ((PULONG)((PBYTE)pso->pvScan0 + dy * pso->lDelta))[dx];
      Match = (Pixel & 0xFFFFFF) == Key;
   }
   _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
   {
      Match = FALSE;
   }
   _SEH2_END;
   return Match;
}

/* Hit testing of a window drawn by UpdateLayeredWindow follows its shape: where its pixels are fully
 * transparent (alpha 0) or match its color key, mouse input goes to the window underneath. */
BOOL FASTCALL
IntLayeredIsPointTransparent(PWND pWnd, LONG x, LONG y)
{
   PLRD_PROP pLrdProp;
   LONG Width, Height, dx, dy;

   if (!(pWnd->ExStyle & WS_EX_LAYERED))
      return FALSE;
   pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);
   if (!pLrdProp)
      return FALSE;
   if (!pLrdProp->UpdateLayered && pLrdProp->is_Layered)
      return (pLrdProp->Flags & LWA_COLORKEY) && IntLayeredIsKeyPixel(pWnd, pLrdProp->Key, x, y);
   if (!pLrdProp->HitMask || !(pLrdProp->PixelAlpha || (pLrdProp->Flags & ULW_COLORKEY)))
      return FALSE;

   Width = pWnd->rcWindow.right - pWnd->rcWindow.left;
   Height = pWnd->rcWindow.bottom - pWnd->rcWindow.top;
   dx = x - pWnd->rcWindow.left;
   dy = y - pWnd->rcWindow.top;
   if (Width <= 0 || Height <= 0 || dx < 0 || dy < 0 || dx >= Width || dy >= Height)
      return FALSE;

   /* The mask has the size of the content, which differs from the window under DPI virtualization. */
   if (Width != pLrdProp->MaskWidth)
      dx = (LONG)((LONGLONG)dx * pLrdProp->MaskWidth / Width);
   if (Height != pLrdProp->MaskHeight)
      dy = (LONG)((LONGLONG)dy * pLrdProp->MaskHeight / Height);
   if (dx >= pLrdProp->MaskWidth || dy >= pLrdProp->MaskHeight)
      return FALSE;

   return (pLrdProp->HitMask[dy * ((pLrdProp->MaskWidth + 7) / 8) + dx / 8] >> (dx & 7)) & 1;
}

/* Builds or refreshes the hit mask from the UpdateLayeredWindow source. Full is the content size, Dirty
 * the part being updated; both are relative to the window. Without a readable source the mask is
 * dropped and the whole window takes input, as before. */
static VOID
IntLayeredUpdateHitMask(PWND pWnd, const UPDATELAYEREDWINDOWINFO *info, const RECT *Full, const RECT *Dirty)
{
   PLRD_PROP pLrdProp = IntGetLayeredProp(pWnd, FALSE);
   BOOL PixelAlpha, ColorKey;
   PDC pdc;
   SURFOBJ *pso;
   LONG Width, Height, Stride, x0, y0, x1, y1, SrcX, SrcY;
   ULONG Key;

   if (!pLrdProp)
      return;
   PixelAlpha = pLrdProp->PixelAlpha;
   ColorKey = (pLrdProp->Flags & ULW_COLORKEY) != 0;
   Width = Full->right - Full->left;
   Height = Full->bottom - Full->top;
   if ((!PixelAlpha && !ColorKey) || Width <= 0 || Height <= 0 || Width > 16384 || Height > 16384)
   {
      IntLayeredFreeHitMask(pLrdProp);
      return;
   }

   pdc = DC_LockDc(info->hdcSrc);
   if (!pdc)
   {
      IntLayeredFreeHitMask(pLrdProp);
      return;
   }
   pso = pdc->dclevel.pSurface ? &pdc->dclevel.pSurface->SurfObj : NULL;
   if (!pso || !pso->pvScan0 ||
       !(pso->iBitmapFormat == BMF_32BPP || (!PixelAlpha && pso->iBitmapFormat == BMF_24BPP)))
   {
      DC_UnlockDc(pdc);
      IntLayeredFreeHitMask(pLrdProp);
      return;
   }

   Stride = (Width + 7) / 8;
   if (!pLrdProp->HitMask || pLrdProp->MaskWidth != Width || pLrdProp->MaskHeight != Height)
   {
      IntLayeredFreeHitMask(pLrdProp);
      pLrdProp->HitMask = ExAllocatePoolZero(PagedPool, Stride * Height, USERTAG_REDIRECT);
      if (!pLrdProp->HitMask)
      {
         DC_UnlockDc(pdc);
         return;
      }
      pLrdProp->MaskWidth = Width;
      pLrdProp->MaskHeight = Height;
      x0 = 0;
      y0 = 0;
      x1 = Width;
      y1 = Height;
   }
   else
   {
      x0 = max(Dirty->left, 0);
      y0 = max(Dirty->top, 0);
      x1 = min(Dirty->right, Width);
      y1 = min(Dirty->bottom, Height);
   }

   SrcX = info->pptSrc ? info->pptSrc->x : 0;
   SrcY = info->pptSrc ? info->pptSrc->y : 0;
   Key = (GetRValue(info->crKey) << 16) | (GetGValue(info->crKey) << 8) | GetBValue(info->crKey);

   _SEH2_TRY
   {
      LONG x, y;

      for (y = y0; y < y1; y++)
      {
         PBYTE MaskRow = pLrdProp->HitMask + y * Stride;
         LONG sy = SrcY + y;
         PBYTE SrcRow = (sy >= 0 && sy < pso->sizlBitmap.cy) ? (PBYTE)pso->pvScan0 + sy * pso->lDelta : NULL;

         for (x = x0; x < x1; x++)
         {
            LONG sx = SrcX + x;
            BOOL Transparent = FALSE;

            if (SrcRow && sx >= 0 && sx < pso->sizlBitmap.cx)
            {
               ULONG Pixel;

               if (pso->iBitmapFormat == BMF_32BPP)
                  Pixel = ((PULONG)SrcRow)[sx];
               else
                  Pixel = SrcRow[sx * 3] | (SrcRow[sx * 3 + 1] << 8) | (SrcRow[sx * 3 + 2] << 16);
               Transparent = (PixelAlpha && (Pixel >> 24) == 0) || (ColorKey && (Pixel & 0xFFFFFF) == Key);
            }
            if (Transparent)
               MaskRow[x / 8] |= (BYTE)(1 << (x & 7));
            else
               MaskRow[x / 8] &= (BYTE)~(1 << (x & 7));
         }
      }
   }
   _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
   {
      IntLayeredFreeHitMask(pLrdProp);
   }
   _SEH2_END;

   DC_UnlockDc(pdc);
}

/* A destroyed window's properties are unlinked without their data: release the layered state here. */
VOID FASTCALL
IntLayeredFreeProp(PWND pWnd)
{
   PLRD_PROP pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);

   if (!pLrdProp)
      return;
   UserRemoveProp(pWnd, AtomLayer, TRUE);
   IntLayeredFreeHitMask(pLrdProp);
   ExFreePoolWithTag(pLrdProp, USERTAG_REDIRECT);
}

BOOL FASTCALL
GetLayeredStatus(PWND pWnd)
{
   PLRD_PROP pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);
   if (pLrdProp)
   {
      return pLrdProp->is_Layered;
   }
   return FALSE;
}

BOOL FASTCALL
SetLayeredStatus(PWND pWnd, BYTE set)
{
   PLRD_PROP pLrdProp = IntGetLayeredProp(pWnd, FALSE);
   if (pLrdProp)
   {
      pLrdProp->is_Layered = set;
      if (!set)
      {
         pLrdProp->PixelAlpha = FALSE;
         pLrdProp->UpdateLayered = FALSE;
         pLrdProp->Flags = 0;
         IntLayeredFreeHitMask(pLrdProp);
      }
      return TRUE;
   }
   return FALSE;
}

/* For the dwm compositor: a layered window's constant alpha / colorkey / flags
 * (LWA_ALPHA / LWA_COLORKEY). Returns FALSE for a non-layered window. */
BOOL FASTCALL
IntCompositionGetLayered(PWND pWnd, BYTE *pAlpha, COLORREF *pKey, DWORD *pFlags)
{
   PLRD_PROP p;
   if (!(pWnd->ExStyle & WS_EX_LAYERED))
      return FALSE;
   p = IntGetLayeredProp(pWnd, FALSE);
   if (!p || (!p->is_Layered && !p->UpdateLayered))
      return FALSE;
   *pAlpha = p->Alpha;
   *pKey = p->Key;
   *pFlags = p->Flags;
   if (p->PixelAlpha)
      *pFlags |= DWM_WINDOW_PREMULTIPLIED_ALPHA;
   return TRUE;
}

/* A layered window painted by UpdateLayeredWindow: its surface is the sprite, USER never repaints it. */
BOOL FASTCALL
IntIsUpdateLayeredWindow(PWND pWnd)
{
   PLRD_PROP p;
   if (!(pWnd->ExStyle & WS_EX_LAYERED))
      return FALSE;
   p = IntGetLayeredProp(pWnd, FALSE);
   return p != NULL && p->UpdateLayered;
}

BOOL FASTCALL
IntSetLayeredWindowAttributes(PWND pWnd,
                              COLORREF crKey,
                              BYTE bAlpha,
                              DWORD dwFlags)
{
   PLRD_PROP pLrdProp;
   INT was_Layered;
   COLORREF oldKey;
   BYTE oldAlpha;
   BYTE oldPixelAlpha;
   BYTE oldUpdateLayered;
   DWORD oldFlags;

   if (!(pWnd->ExStyle & WS_EX_LAYERED) )
   {
      ERR("Not a Layered Window!\n");
      return FALSE;
   }

   pLrdProp = IntGetLayeredProp(pWnd, TRUE);
   if (!pLrdProp)
   {
      ERR("failed to allocate LRD_PROP\n");
      return FALSE;
   }

   if (pLrdProp)
   {
      was_Layered = pLrdProp->is_Layered;
      oldKey = pLrdProp->Key;
      oldAlpha = pLrdProp->Alpha;
      oldPixelAlpha = pLrdProp->PixelAlpha;
      oldUpdateLayered = pLrdProp->UpdateLayered;
      oldFlags = pLrdProp->Flags;

      pLrdProp->Key = crKey;

      if (dwFlags & LWA_ALPHA)
      {
         pLrdProp->Alpha = bAlpha;
      }
      else
      {
         if (!pLrdProp->is_Layered) pLrdProp->Alpha = 0;
      }

      pLrdProp->Flags = dwFlags;
      pLrdProp->PixelAlpha = FALSE;
      pLrdProp->UpdateLayered = FALSE;
      pLrdProp->is_Layered = 1;
      IntLayeredFreeHitMask(pLrdProp);
      pLrdProp->InputTransparent = (dwFlags & LWA_ALPHA) && bAlpha == 0;
  
      if (!was_Layered || oldUpdateLayered)
         co_UserRedrawWindow(pWnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME |
                             (oldUpdateLayered ? RDW_ALLCHILDREN : 0));

      if (!was_Layered || oldKey != pLrdProp->Key ||
          oldAlpha != pLrdProp->Alpha || oldPixelAlpha != pLrdProp->PixelAlpha ||
          oldUpdateLayered != pLrdProp->UpdateLayered || oldFlags != pLrdProp->Flags)
      {
         IntCompositionDamageWindowMetadata(pWnd);
      }
   }
   // FIXME: Now set some bits to the Window DC!!!!
   return TRUE;
}

static BOOL
IntSetUpdateLayeredAttributes(PWND pWnd, const UPDATELAYEREDWINDOWINFO *info)
{
   PLRD_PROP pLrdProp = IntGetLayeredProp(pWnd, TRUE);
   DWORD Flags = info->dwFlags & (ULW_COLORKEY | ULW_ALPHA);
   BYTE Alpha = (Flags & ULW_ALPHA) ? info->pblend->SourceConstantAlpha : 255;
   BYTE PixelAlpha = (Flags & ULW_ALPHA) && (info->pblend->AlphaFormat & AC_SRC_ALPHA);
   BOOL Changed;

   if (!pLrdProp)
      return FALSE;
   Changed = !pLrdProp->UpdateLayered || pLrdProp->Key != info->crKey ||
             pLrdProp->Alpha != Alpha || pLrdProp->PixelAlpha != PixelAlpha ||
             pLrdProp->Flags != Flags;
   pLrdProp->Key = info->crKey;
   pLrdProp->Alpha = Alpha;
   pLrdProp->PixelAlpha = PixelAlpha;
   pLrdProp->UpdateLayered = TRUE;
   pLrdProp->Flags = Flags;
   /* A window drawn with constant alpha 0 is invisible and takes no input, as with SetLayeredWindowAttributes. */
   pLrdProp->InputTransparent = (Flags & ULW_ALPHA) && Alpha == 0;
   if (Changed)
      IntCompositionDamageWindowMetadata(pWnd);
   return TRUE;
}

BOOL FASTCALL
IntUpdateLayeredWindowI( PWND pWnd,
                         UPDATELAYEREDWINDOWINFO *info )
{
   PWND Parent;
   RECT Window, Client;
   SIZE Offset;
   BOOL ret = FALSE;
   DWORD flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW;

   Window = pWnd->rcWindow;
   Client = pWnd->rcClient;

   Parent = pWnd->spwndParent;
   if (pWnd->style & WS_CHILD && Parent)
   {
      RECTL_vOffsetRect(&Window, - Parent->rcClient.left, - Parent->rcClient.top);
      RECTL_vOffsetRect(&Client, - Parent->rcClient.left, - Parent->rcClient.top);
   }

   if (info->pptDst)
   {
      Offset.cx = info->pptDst->x - Window.left;
      Offset.cy = info->pptDst->y - Window.top;
      RECTL_vOffsetRect( &Client, Offset.cx, Offset.cy );
      RECTL_vOffsetRect( &Window, Offset.cx, Offset.cy );
      flags &= ~SWP_NOMOVE;
   }
   if (info->psize)
   {
      Offset.cx = info->psize->cx - (Window.right  - Window.left);
      Offset.cy = info->psize->cy - (Window.bottom - Window.top);
      if (info->psize->cx <= 0 || info->psize->cy <= 0)
      {
          ERR("Update Layered Invalid Parameters\n");
          EngSetLastError( ERROR_INVALID_PARAMETER );
          return FALSE;
      }
      if ((info->dwFlags & ULW_EX_NORESIZE) && (Offset.cx || Offset.cy))
      {
          ERR("Wrong Size\n");
          EngSetLastError( ERROR_INCORRECT_SIZE );
          return FALSE;
      }
      Client.right  += Offset.cx;
      Client.bottom += Offset.cy;
      Window.right  += Offset.cx;
      Window.bottom += Offset.cy;
      flags &= ~SWP_NOSIZE;
   }

   if (info->hdcSrc)
   {
      HDC hdc, hdcBuffer, hdcBlend;
      RECT Rect, Full;
      BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, 0 };
      COLORREF color_key = (info->dwFlags & ULW_COLORKEY) ? info->crKey : CLR_INVALID;
      HBITMAP hOldBitmap, hbmSrc;
      DIBSECTION dibs;
      BOOL bComposited, bDirect;
      LONG SrcX, SrcY;

      Rect = Window;

      RECTL_vOffsetRect( &Rect, -Window.left, -Window.top );
      if (UserDpiIsVirtualWindow(pWnd))
      {
         RECT Logical = Window;

         if ((pWnd->style & WS_CHILD) && Parent)
            RECTL_vOffsetRect(&Logical, Parent->rcClient.left, Parent->rcClient.top);
         UserDpiRectToLogical(&Logical);
         Rect.right = Logical.right - Logical.left;
         Rect.bottom = Logical.bottom - Logical.top;
      }

      TRACE("H %d W %d\n",Rect.bottom - Rect.top,Rect.right - Rect.left);
      Full = Rect;

      /* hdcDst names the screen the caller works for; it is not where the
       * bits go. They always go to the window itself, as on Windows: with
       * the caller's screen DC they were drawn on the screen and the window
       * kept an empty surface. */
      hdc = UserGetDCEx(pWnd, NULL, DCX_USESTYLE);
      if (!hdc)
      {
         EngSetLastError(ERROR_INVALID_WINDOW_HANDLE);
         return FALSE;
      }

      bComposited = IntCompositionIsEnabled();
      bDirect = bComposited ||
                ((color_key == CLR_INVALID) && (info->prcDirty == NULL));
      hbmSrc = NULL;
      hdcBuffer = NULL;
      hOldBitmap = NULL;
      hdcBlend = info->hdcSrc;

      if (!bDirect)
      {
         hbmSrc = NtGdiCreateCompatibleBitmap(info->hdcSrc, Rect.right - Rect.left, Rect.bottom - Rect.top);

         GreGetObject(hbmSrc, sizeof(DIBSECTION), &dibs);

         TRACE("Source Bitmap bc %d\n",dibs.dsBmih.biBitCount);

         hdcBuffer = NtGdiCreateCompatibleDC(hdc);

         hOldBitmap = (HBITMAP)NtGdiSelectBitmap(hdcBuffer, hbmSrc);
         hdcBlend = hdcBuffer;

         NtGdiStretchBlt(hdcBuffer,
                         Rect.left,
                         Rect.top,
                         Rect.right - Rect.left,
                         Rect.bottom - Rect.top,
                         info->hdcSrc,
                         Rect.left + (info->pptSrc ? info->pptSrc->x : 0),
                         Rect.top  + (info->pptSrc ? info->pptSrc->y : 0),
                         Rect.right - Rect.left,
                         Rect.bottom - Rect.top,
                         SRCCOPY,
                         color_key);
      }

      if (info->prcDirty)
      {
         ERR("prcDirty\n");
         RECTL_bIntersectRect( &Rect, &Rect, info->prcDirty );
         if (!bComposited)
            NtGdiPatBlt(hdc,
                        Rect.left,
                        Rect.top,
                        Rect.right - Rect.left,
                        Rect.bottom - Rect.top,
                        BLACKNESS);
      }

      SrcX = Rect.left + ((bDirect && info->pptSrc) ? info->pptSrc->x : 0);
      SrcY = Rect.top + ((bDirect && info->pptSrc) ? info->pptSrc->y : 0);

      if (info->dwFlags & ULW_ALPHA)
      {
         blend = *info->pblend;
         TRACE("ULW_ALPHA bop %d Alpha %d aF %d\n", blend.BlendOp, blend.SourceConstantAlpha, blend.AlphaFormat);
      }

      if (bComposited)
      {
         ret = NtGdiStretchBlt(hdc,
                               Rect.left,
                               Rect.top,
                               Rect.right - Rect.left,
                               Rect.bottom - Rect.top,
                               hdcBlend,
                               SrcX,
                               SrcY,
                               Rect.right - Rect.left,
                               Rect.bottom - Rect.top,
                               SRCCOPY,
                               0);
      }
      else
      {
         ret = NtGdiAlphaBlend(hdc,
                               Rect.left,
                               Rect.top,
                               Rect.right - Rect.left,
                               Rect.bottom - Rect.top,
                               hdcBlend,
                               SrcX,
                               SrcY,
                               Rect.right - Rect.left,
                               Rect.bottom - Rect.top,
                               blend,
                               0);
      }

      if (hdcBuffer) NtGdiSelectBitmap(hdcBuffer, hOldBitmap);
      if (hbmSrc) GreDeleteObject(hbmSrc);
      if (hdcBuffer) IntGdiDeleteDC(hdcBuffer, FALSE);
      UserReleaseDC(pWnd, hdc, FALSE);
      if (ret && !IntSetUpdateLayeredAttributes(pWnd, info))
      {
         EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
         ret = FALSE;
      }
      if (ret)
         IntLayeredUpdateHitMask(pWnd, info, &Full, &Rect);
   }
   else
   {
      /* No source: the window keeps its content, and a new constant alpha or colorkey still applies, as on
       * Windows. A fade then sends its frame once and only the alpha afterwards. */
      ret = TRUE;
      if ((info->dwFlags & (ULW_ALPHA | ULW_COLORKEY)) && IntIsUpdateLayeredWindow(pWnd) &&
          !IntSetUpdateLayeredAttributes(pWnd, info))
      {
         EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
         ret = FALSE;
      }
   }

   co_WinPosSetWindowPosSilent(pWnd, Window.left, Window.top, Window.right - Window.left, Window.bottom - Window.top, flags);
   return ret;
}


/*
 * @implemented
 */
BOOL
APIENTRY
NtUserGetLayeredWindowAttributes(
    HWND hwnd,
    COLORREF *pcrKey,
    BYTE *pbAlpha,
    DWORD *pdwFlags)
{
   PLRD_PROP pLrdProp;
   PWND pWnd;
   BOOL Ret = FALSE;

   TRACE("Enter NtUserGetLayeredWindowAttributes\n");
   UserEnterShared();

   if (!(pWnd = UserGetWindowObject(hwnd)) ||
       !(pWnd->ExStyle & WS_EX_LAYERED) )
   {
      ERR("Not a Layered Window!\n");
      goto Exit;
   }

   pLrdProp = UserGetProp(pWnd, AtomLayer, TRUE);

   if (!pLrdProp)
   {
      TRACE("No Prop!\n");
      goto Exit;
   }

   if (pLrdProp->is_Layered == 0)
   {
      goto Exit;
   }

   _SEH2_TRY
   {
      if (pcrKey)
      {
          ProbeForWrite(pcrKey, sizeof(*pcrKey), 1);
          *pcrKey = pLrdProp->Key;
      }
      if (pbAlpha)
      {
          ProbeForWrite(pbAlpha, sizeof(*pbAlpha), 1);
          *pbAlpha = pLrdProp->Alpha;
      }
      if (pdwFlags)
      {
          ProbeForWrite(pdwFlags, sizeof(*pdwFlags), 1);
          *pdwFlags = pLrdProp->Flags;
      }
   }
   _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
   {
      SetLastNtError(_SEH2_GetExceptionCode());
      _SEH2_YIELD(goto Exit);
   }
   _SEH2_END;

   Ret = TRUE;

Exit:
   TRACE("Leave NtUserGetLayeredWindowAttributes, ret=%i\n", Ret);
   UserLeave();
   return Ret;
}

/*
 * @implemented
 */
BOOL APIENTRY
NtUserSetLayeredWindowAttributes(HWND hwnd,
			   COLORREF crKey,
			   BYTE bAlpha,
			   DWORD dwFlags)
{
   PWND pWnd;
   BOOL Ret = FALSE;

   TRACE("Enter NtUserSetLayeredWindowAttributes\n");
   UserEnterExclusive();

   if (!(pWnd = UserGetWindowObject(hwnd)) ||
       !(pWnd->ExStyle & WS_EX_LAYERED) )
   {
      ERR("Not a Layered Window!\n");
      goto Exit;
   }

   if (!IntUipiCheckWindowChange(pWnd))
      goto Exit;

   Ret = IntSetLayeredWindowAttributes(pWnd, crKey, bAlpha, dwFlags);
Exit:
   TRACE("Leave NtUserSetLayeredWindowAttributes, ret=%i\n", Ret);
   UserLeave();
   return Ret;
}

/*
 * @implemented
 */
BOOL
APIENTRY
NtUserUpdateLayeredWindow(
   HWND hwnd,
   HDC hdcDst,
   POINT *pptDst,
   SIZE *psize,
   HDC hdcSrc,
   POINT *pptSrc,
   COLORREF crKey,
   BLENDFUNCTION *pblend,
   DWORD dwFlags,
   RECT *prcDirty)
{
   UPDATELAYEREDWINDOWINFO info;
   POINT Dst, Src; 
   SIZE Size;
   RECT Dirty;
   BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, 0 };
   PWND pWnd;
   BOOL Ret = FALSE;

   TRACE("Enter NtUserUpdateLayeredWindow\n");
   UserEnterExclusive();

   if (!(pWnd = UserGetWindowObject(hwnd)))
   {
      goto Exit;
   }

   _SEH2_TRY
   {
      if (pptDst)
      {
         ProbeForRead(pptDst, sizeof(POINT), 1);
         Dst = *pptDst;
      }
      if (pptSrc)
      {
         ProbeForRead(pptSrc, sizeof(POINT), 1);
         Src = *pptSrc;
      }
      if (psize)
      {
         ProbeForRead(psize, sizeof(SIZE), 1);
         Size = *psize;
      }
      if (pblend)
      {
         ProbeForRead(pblend, sizeof(BLENDFUNCTION), 1);
         blend = *pblend;
      }
      if (prcDirty)
      {
         ProbeForRead(prcDirty, sizeof(RECT), 1);
         Dirty = *prcDirty;
      }
   }
   _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
   {
      EngSetLastError( ERROR_INVALID_PARAMETER );
      _SEH2_YIELD(goto Exit);
   }
   _SEH2_END;

   if ( GetLayeredStatus(pWnd) ||
        dwFlags & ~(ULW_COLORKEY | ULW_ALPHA | ULW_OPAQUE | ULW_EX_NORESIZE) ||
       !(pWnd->ExStyle & WS_EX_LAYERED) )
   {
      ERR("Layered Window Invalid Parameters\n");
      EngSetLastError( ERROR_INVALID_PARAMETER );
      goto Exit;
   }

   if (UserDpiIsVirtualCaller())
   {
      INT X = pptDst ? Dst.x : 0, Y = pptDst ? Dst.y : 0;
      INT Cx = psize ? Size.cx : 0, Cy = psize ? Size.cy : 0;

      UserDpiWindowPosToPhysical(pWnd, &X, &Y, &Cx, &Cy, (pptDst ? 0 : SWP_NOMOVE) | (psize ? 0 : SWP_NOSIZE));
      Dst.x = X;
      Dst.y = Y;
      Size.cx = Cx;
      Size.cy = Cy;
   }

   /* No size means the current one (only meaningful when hdcSrc is NULL too, as on Windows). */
   info.cbSize   = sizeof(info);
   info.hdcDst   = hdcDst;
   info.pptDst   = pptDst? &Dst : NULL;
   info.psize    = psize ? &Size : NULL;
   info.hdcSrc   = hdcSrc;
   info.pptSrc   = pptSrc ? &Src : NULL;
   info.crKey    = crKey;
   info.pblend   = &blend;
   info.dwFlags  = dwFlags;
   info.prcDirty = prcDirty ? &Dirty : NULL;
   Ret = IntUpdateLayeredWindowI( pWnd, &info );
Exit:
   TRACE("Leave NtUserUpdateLayeredWindow, ret=%i\n", Ret);
   UserLeave();
   return Ret;
}

/* EOF */
