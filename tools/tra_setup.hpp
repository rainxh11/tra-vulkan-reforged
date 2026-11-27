#pragma once
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <deque>
#define CLAY_IMPLEMENTATION
#include "vendor/clay/clay.h"
#include "tra_setup_config.hpp"

// Clay owns the entire visible client area. Hidden original controls are used only
// as the game's display-settings model, so mode filtering and registry writes stay compatible.
namespace tra::setup {
constexpr UINT LayoutMessage=WM_APP+0x317;
inline HHOOK hook=nullptr;
inline ULONG_PTR gdiplusToken=0;
enum class WidgetKind {Button,Tab,Toggle,Combo,Number,Slider,Menu};
struct Widget {
    int token;WidgetKind kind;std::string text,value;bool active=false;float fraction=0;
    Clay_BoundingBox bounds{};bool inContent=false;
};
struct State {
    HWND window=nullptr;bool ready=false,down=false;float scale=1,mouseX=-1,mouseY=-1,scrollGrab=0;
    int page=0,file=0,focus=1,drag=0,popup=0,popupStart=0,popupSelection=0;bool selectAll=false;
    size_t caret=0;std::string error;
    IStream* stream=nullptr;Gdiplus::Bitmap* logo=nullptr;Gdiplus::Rect crop;
    std::unique_ptr<Configuration> configuration;
    std::vector<uint8_t> arena;Clay_Context* context=nullptr;
    std::deque<std::string> strings;std::deque<Widget> widgets;
    std::vector<std::string> choices;Clay_BoundingBox popupAnchor{},content{};
    bool buildingContent=false;
    ~State() { delete logo;if(stream)stream->Release(); }
};
inline Clay_ElementId id(int n) { return Clay_GetElementIdWithIndex(CLAY_STRING("TRA.Setup"),uint32_t(n)); }
inline Gdiplus::Color color(Clay_Color c) { return Gdiplus::Color(BYTE(c.a),BYTE(c.r),BYTE(c.g),BYTE(c.b)); }
inline bool contains(Clay_BoundingBox r,float x,float y) { return x>=r.x&&x<r.x+r.width&&y>=r.y&&y<r.y+r.height; }
inline Clay_String textString(State* s,std::string text) {
    s->strings.push_back(std::move(text));const auto& t=s->strings.back();return {false,int32_t(t.size()),t.c_str()};
}
inline Clay_ElementDeclaration box(float height=0,bool vertical=false) {
    Clay_ElementDeclaration d{};d.layout.sizing.width=CLAY_SIZING_GROW(0);
    d.layout.sizing.height=height>0?CLAY_SIZING_FIXED(height):CLAY_SIZING_GROW(0);
    d.layout.layoutDirection=vertical?CLAY_TOP_TO_BOTTOM:CLAY_LEFT_TO_RIGHT;return d;
}
inline void text(State* s,const std::string& value,int size=13,bool bold=false,Clay_Color ink={40,44,49,255}) {
    Clay_TextElementConfig cfg{};cfg.fontSize=uint16_t(size);cfg.fontId=bold?1:0;cfg.textColor=ink;
    CLAY_TEXT(textString(s,value),cfg);
}
inline Clay_Dimensions measure(Clay_StringSlice value,Clay_TextElementConfig* config,void*) {
    auto wide=toWide(std::string(value.chars,value.length));Gdiplus::Bitmap bitmap(1,1,PixelFormat32bppARGB);
    Gdiplus::Graphics g(&bitmap);Gdiplus::Font f(L"Segoe UI",float(config->fontSize),config->fontId?Gdiplus::FontStyleBold:Gdiplus::FontStyleRegular,Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsMeasureTrailingSpaces|Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF bounds;g.MeasureString(wide.c_str(),int(wide.size()),&f,Gdiplus::PointF(0,0),&fmt,&bounds);
    return {std::ceil(bounds.Width)+1,std::ceil(config->fontSize*1.4f)};
}
inline void clayError(Clay_ErrorData error) { OutputDebugStringA(std::string(error.errorText.chars,error.errorText.length).c_str()); }
inline void loadLogo(State* s) {
    auto module=GetModuleHandleW(nullptr);auto resource=FindResourceW(module,MAKEINTRESOURCEW(700),MAKEINTRESOURCEW(10));if(!resource)return;
    auto size=SizeofResource(module,resource);auto memory=GlobalAlloc(GMEM_MOVEABLE,size);if(!memory)return;
    auto bytes=GlobalLock(memory);if(!bytes){GlobalFree(memory);return;}
    std::memcpy(bytes,LockResource(LoadResource(module,resource)),size);GlobalUnlock(memory);
    if(FAILED(CreateStreamOnHGlobal(memory,TRUE,&s->stream))){GlobalFree(memory);return;}
    s->logo=Gdiplus::Bitmap::FromStream(s->stream);if(s->logo->GetLastStatus()!=Gdiplus::Ok){delete s->logo;s->logo=nullptr;return;}
    int w=s->logo->GetWidth(),h=s->logo->GetHeight();s->crop=Gdiplus::Rect(0,0,w,h);
    Gdiplus::BitmapData pixels;Gdiplus::Rect all(0,0,w,h);
    if(s->logo->LockBits(&all,Gdiplus::ImageLockModeRead,PixelFormat32bppARGB,&pixels)==Gdiplus::Ok){
        int l=w,t=h,r=0,b=0;
        for(int y=0;y<h;++y){auto* row=reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(pixels.Scan0)+y*pixels.Stride);
            for(int x=0;x<w;++x){auto v=row[x];if((v>>24)>16&&std::max({v&255u,(v>>8)&255u,(v>>16)&255u})>18){l=std::min(l,x);t=std::min(t,y);r=std::max(r,x+1);b=std::max(b,y+1);}}}
        s->logo->UnlockBits(&pixels);if(r>l&&b>t)s->crop=Gdiplus::Rect(l,t,r-l,b-t);
    }
}
inline Widget* find(State* s,int token) { for(auto& w:s->widgets)if(w.token==token)return &w;return nullptr; }
inline Widget* hit(State* s,float x,float y) {
    for(auto it=s->widgets.rbegin();it!=s->widgets.rend();++it)
        if(contains(it->bounds,x,y)&&(!it->inContent||contains(s->content,x,y))&&(!s->popup||it->kind==WidgetKind::Menu))return &*it;
    return nullptr;
}
inline void widget(State* s,int token,WidgetKind kind,const std::string& label,const std::string& value="",bool active=false,float fraction=0,float width=0,float height=36) {
    s->widgets.push_back({token,kind,label,value,active,fraction,{},s->buildingContent});
    auto d=box(height);if(width>0)d.layout.sizing.width=CLAY_SIZING_FIXED(width);
    d.custom.customData=&s->widgets.back();CLAY(id(token),d){}
}
inline std::string nativeText(State* s,int ident) {
    auto control=GetDlgItem(s->window,ident);wchar_t buffer[512]{};GetWindowTextW(control,buffer,512);return toUtf8(buffer);
}
inline void displayRow(State* s,int ident,const char* label,WidgetKind kind) {
    auto d=box(42);d.layout.childGap=16;d.layout.childAlignment.y=CLAY_ALIGN_Y_CENTER;
    CLAY(id(40000+ident),d){
        auto l=box(32);l.layout.sizing.width=CLAY_SIZING_FIXED(146);l.layout.childAlignment.y=CLAY_ALIGN_Y_CENTER;
        CLAY(id(42000+ident),l){text(s,label);}
        float fraction=0;std::string value=nativeText(s,ident);
        if(kind==WidgetKind::Slider){auto c=GetDlgItem(s->window,ident);auto lo=SendMessageW(c,TBM_GETRANGEMIN,0,0),hi=SendMessageW(c,TBM_GETRANGEMAX,0,0),pos=SendMessageW(c,TBM_GETPOS,0,0);fraction=hi==lo?0:float(pos-lo)/float(hi-lo);value=std::to_string(pos);}
        widget(s,10000+ident,kind,"",value,false,fraction);
    }
}
inline void nativeToggle(State* s,int ident,const char* label) {
    widget(s,10000+ident,WidgetKind::Toggle,label,"",SendMessageW(GetDlgItem(s->window,ident),BM_GETCHECK,0,0)==BST_CHECKED);
}
inline void advancedRow(State* s,int index) {
    auto& o=s->configuration->options[index];auto row=box(o.help.empty()?48:76);row.layout.childGap=16;row.layout.childAlignment.y=CLAY_ALIGN_Y_CENTER;
    CLAY(id(45000+index),row){
        auto label=box(0,true);label.layout.childGap=2;label.layout.sizing.height=CLAY_SIZING_FIT(0);label.layout.padding={0,0,5,5};
        CLAY(id(46000+index),label){text(s,toUtf8(o.label));if(!o.help.empty())text(s,toUtf8(o.help),11,false,{111,113,117,255});}
        if(o.kind==Kind::Toggle)widget(s,200+index,WidgetKind::Toggle,"",o.value,o.value=="true",0,58);
        else widget(s,200+index,o.kind==Kind::Number?WidgetKind::Number:WidgetKind::Combo,"",o.value,false,0,136);
    }
}
inline Clay_RenderCommandArray layout(State* s,float width,float height) {
    Clay_SetCurrentContext(s->context);Clay_SetLayoutDimensions({width,height});Clay_SetPointerState({s->mouseX,s->mouseY},s->down);
    s->strings.clear();s->widgets.clear();Clay_BeginLayout();
    auto root=box();root.backgroundColor={251,250,247,255};
    CLAY(id(90000),root){
        auto art=box();art.layout.sizing.width=CLAY_SIZING_FIXED(s->logo?height*s->crop.Width/s->crop.Height:height*.76f);
        art.image.imageData=s->logo;art.aspectRatio.aspectRatio=s->logo?float(s->crop.Width)/s->crop.Height:.76f;
        CLAY(id(90001),art){}
        auto panel=box(0,true);panel.layout.padding={26,26,23,20};panel.layout.childGap=12;
        CLAY(id(90002),panel){
            auto title=box(64,true);title.layout.childGap=2;
            CLAY(id(90003),title){text(s,"TOMB RAIDER",12,true,{144,103,49,255});text(s,"Anniversary Settings",26,true);}
            auto tabs=box(42);tabs.layout.childGap=6;
            CLAY(id(90004),tabs){widget(s,10,WidgetKind::Tab,"Display Settings","",s->page==0);widget(s,11,WidgetKind::Tab,"Advanced","",s->page==1);}
            if(s->page){auto tabs=box(34);tabs.layout.childGap=5;
                CLAY(id(90005),tabs){widget(s,20,WidgetKind::Tab,"Tweaks","",s->file==0,0,0,32);widget(s,21,WidgetKind::Tab,"Geometry","",s->file==1,0,0,32);widget(s,22,WidgetKind::Tab,"DXVK","",s->file==2,0,0,32);}
                text(s,s->file==0?"Gameplay & rendering / tweaks.toml":s->file==1?"Geometry detail / geometry.toml":"Vulkan rendering / dxvk.conf",15,true);
            }
            auto scroll=box(0,true);scroll.layout.childGap=4;scroll.layout.padding={0,10,0,6};scroll.clip.vertical=true;
            auto offset=Clay_GetScrollContainerData(id(91000+s->page*3+s->file));if(offset.found)scroll.clip.childOffset=*offset.scrollPosition;
            CLAY(id(91000+s->page*3+s->file),scroll){
                s->buildingContent=true;
                if(!s->page){
                    displayRow(s,1003,"Display adapter",WidgetKind::Combo);displayRow(s,1004,"Resolution",WidgetKind::Combo);
                    displayRow(s,1005,"Refresh rate",WidgetKind::Combo);displayRow(s,1047,"Antialiasing",WidgetKind::Combo);
                    displayRow(s,1021,"Contrast",WidgetKind::Slider);displayRow(s,1028,"Brightness",WidgetKind::Slider);
                    auto heading=box(28);heading.layout.childAlignment.y=CLAY_ALIGN_Y_CENTER;CLAY(id(92000),heading){text(s,"VISUAL EFFECTS",11,true,{116,108,96,255});}
                    auto effects=box(38);effects.layout.childGap=10;CLAY(id(92001),effects){nativeToggle(s,1016,"Fullscreen effects");nativeToggle(s,1034,"Depth of field");}
                    CLAY(id(92002),effects){nativeToggle(s,1007,"VSync");nativeToggle(s,1045,"Reflections");}
                    CLAY(id(92003),effects){nativeToggle(s,1035,"Shadows");nativeToggle(s,1046,"Water effects");}
                }else{
                    for(int i=0;i<int(s->configuration->options.size());++i)if(s->configuration->options[i].file==s->file)advancedRow(s,i);
                }
                s->buildingContent=false;
            }
            if(!s->error.empty()) {auto e=box(54);e.backgroundColor={255,237,232,255};e.layout.padding={10,10,5,5};CLAY(id(92004),e){text(s,s->error,12,false,{158,45,27,255});}}
            auto hint=box(28);CLAY(id(92005),hint){text(s,s->page?"Advanced changes take effect after restarting the game.":"Choose your display and visual preferences.",11,false,{117,115,111,255});}
            auto footer=box(38);footer.layout.childGap=8;
            CLAY(id(92006),footer){widget(s,3,WidgetKind::Button,"Reset tab","",false,0,104,38);auto gap=box(38);CLAY(id(92007),gap){}widget(s,2,WidgetKind::Button,"Cancel","",false,0,82,38);widget(s,1,WidgetKind::Button,"Save settings","",true,0,132,38);}
        }
        if(s->popup&&!s->choices.empty()){
            float menuHeight=std::min(8,int(s->choices.size()))*32.f+8;
            auto menu=box(menuHeight,true);menu.layout.sizing.width=CLAY_SIZING_FIXED(s->popupAnchor.width);menu.layout.padding={4,4,4,4};
            menu.backgroundColor={255,255,255,255};menu.border.color={195,184,166,255};menu.border.width={1,1,1,1,0};menu.cornerRadius=CLAY_CORNER_RADIUS(6);
            menu.floating.attachTo=CLAY_ATTACH_TO_ROOT;menu.floating.zIndex=20;menu.floating.offset={s->popupAnchor.x,std::min(s->popupAnchor.y+s->popupAnchor.height+3,height-menuHeight-6)};
            CLAY(id(93000),menu){for(int i=s->popupStart;i<std::min(s->popupStart+8,int(s->choices.size()));++i)widget(s,30000+i,WidgetKind::Menu,s->choices[i],"",i==s->popupSelection,0,0,32);}
        }
    }
    auto commands=Clay_EndLayout(1.f/60);for(auto& w:s->widgets)w.bounds=Clay_GetElementData(id(w.token)).boundingBox;
    s->content=Clay_GetElementData(id(91000+s->page*3+s->file)).boundingBox;return commands;
}
inline void roundPath(Gdiplus::GraphicsPath& path,Gdiplus::RectF r,float radius) {
    radius=std::min(radius,std::min(r.Width,r.Height)/2);if(radius<=0){path.AddRectangle(r);return;}
    auto d=radius*2;path.AddArc(r.X,r.Y,d,d,180,90);path.AddArc(r.GetRight()-d,r.Y,d,d,270,90);path.AddArc(r.GetRight()-d,r.GetBottom()-d,d,d,0,90);path.AddArc(r.X,r.GetBottom()-d,d,d,90,90);path.CloseFigure();
}
inline void fill(Gdiplus::Graphics& g,Gdiplus::RectF r,Gdiplus::Color c,float radius=0) {Gdiplus::GraphicsPath path;roundPath(path,r,radius);Gdiplus::SolidBrush b(c);g.FillPath(&b,&path);}
inline void stroke(Gdiplus::Graphics& g,Gdiplus::RectF r,Gdiplus::Color c,float radius=0,float width=1) {Gdiplus::GraphicsPath path;roundPath(path,r,radius);Gdiplus::Pen p(c,width);g.DrawPath(&p,&path);}
inline void drawText(Gdiplus::Graphics& g,const std::string& value,Gdiplus::RectF r,float size,Gdiplus::Color c,bool bold=false,bool center=false) {
    auto wide=toWide(value);Gdiplus::Font f(L"Segoe UI",size,bold?Gdiplus::FontStyleBold:Gdiplus::FontStyleRegular,Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(c);Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);if(center)fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(wide.c_str(),int(wide.size()),&f,r,&fmt,&brush);
}
inline void drawWidget(State* s,Gdiplus::Graphics& g,Widget& w,Clay_BoundingBox b) {
    Gdiplus::RectF r(b.x+.5f,b.y+.5f,b.width-1,b.height-1);bool hover=contains(b,s->mouseX,s->mouseY)&&(!s->popup||w.kind==WidgetKind::Menu);
    auto ink=Gdiplus::Color(40,44,49),gold=Gdiplus::Color(139,94,35),line=Gdiplus::Color(212,208,199);
    if(w.kind==WidgetKind::Button||w.kind==WidgetKind::Tab||w.kind==WidgetKind::Menu){
        auto bg=w.kind==WidgetKind::Button&&w.active?gold:w.active?Gdiplus::Color(237,228,214):hover?Gdiplus::Color(240,237,230):Gdiplus::Color(251,250,247);
        fill(g,r,bg,5);if(w.kind==WidgetKind::Button)stroke(g,r,w.active?gold:line,5);
        drawText(g,w.text,r,13,w.kind==WidgetKind::Button&&w.active?Gdiplus::Color::White:ink,w.active||w.kind==WidgetKind::Tab,true);
    }else if(w.kind==WidgetKind::Toggle){
        bool compact=w.text.empty();float x=compact?r.X+(r.Width-38)/2:r.X+2,y=r.Y+(r.Height-22)/2;
        fill(g,{x,y,38,22},w.active?gold:Gdiplus::Color(203,201,195),11);fill(g,{x+(w.active?19:3),y+3,16,16},Gdiplus::Color::White,8);
        if(!compact)drawText(g,w.text,{x+48,r.Y,r.Width-48,r.Height},12,ink);
    }else if(w.kind==WidgetKind::Slider){
        float x=r.X+8,y=r.Y+r.Height/2,span=r.Width-55;fill(g,{x,y-2,span,4},line,2);fill(g,{x,y-2,span*w.fraction,4},gold,2);
        fill(g,{x+span*w.fraction-6,y-6,12,12},gold,6);drawText(g,w.value,{r.GetRight()-37,r.Y,35,r.Height},12,ink,false,true);
    }else{
        fill(g,r,Gdiplus::Color::White,5);stroke(g,r,line,5);
        auto content=Gdiplus::RectF(r.X+10,r.Y,r.Width-(w.kind==WidgetKind::Combo?30:18),r.Height);
        if(w.kind==WidgetKind::Number&&s->focus==w.token&&s->selectAll)fill(g,{content.X,content.Y+7,content.Width,content.Height-14},Gdiplus::Color(231,219,198),2);
        drawText(g,w.value,content,13,ink);
        if(w.kind==WidgetKind::Combo){Gdiplus::Pen p(Gdiplus::Color(110,107,101),1.5f);float x=r.GetRight()-17,y=r.Y+r.Height/2;g.DrawLine(&p,x-3,y-2,x,y+1);g.DrawLine(&p,x,y+1,x+3,y-2);}
        if(w.kind==WidgetKind::Number&&s->focus==w.token&&!s->selectAll&&GetTickCount64()%1000<550){
            auto n=std::min(s->caret,w.value.size());Clay_TextElementConfig cfg{};cfg.fontSize=13;auto a=w.value.substr(0,n);auto extent=measure({int32_t(a.size()),a.data(),a.data()},&cfg,nullptr);
            Gdiplus::Pen p(ink,1);float x=std::min(content.X+extent.width,content.GetRight());g.DrawLine(&p,x,r.Y+9,x,r.GetBottom()-9);
        }
    }
    if(s->focus==w.token){auto inset=Gdiplus::RectF(r.X+2,r.Y+2,r.Width-4,r.Height-4);stroke(g,inset,Gdiplus::Color(178,135,74),4,1);}
}
inline void paint(State* s) {
    PAINTSTRUCT ps;auto dc=BeginPaint(s->window,&ps);RECT r;GetClientRect(s->window,&r);
    if(r.right>0&&r.bottom>0){
        Gdiplus::Bitmap buffer(r.right,r.bottom,PixelFormat32bppPARGB);Gdiplus::Graphics g(&buffer);g.Clear(Gdiplus::Color(251,250,247));
        g.ScaleTransform(s->scale,s->scale);g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        auto commands=layout(s,r.right/s->scale,r.bottom/s->scale);std::vector<Gdiplus::GraphicsState> clips;
        for(int i=0;i<commands.length;++i){auto& c=commands.internalArray[i];auto b=c.boundingBox;Gdiplus::RectF rect(b.x,b.y,b.width,b.height);
            switch(c.commandType){
            case CLAY_RENDER_COMMAND_TYPE_RECTANGLE:fill(g,rect,color(c.renderData.rectangle.backgroundColor),c.renderData.rectangle.cornerRadius.topLeft);break;
            case CLAY_RENDER_COMMAND_TYPE_BORDER:stroke(g,rect,color(c.renderData.border.color),c.renderData.border.cornerRadius.topLeft);break;
            case CLAY_RENDER_COMMAND_TYPE_IMAGE:if(s->logo)g.DrawImage(s->logo,rect,float(s->crop.X),float(s->crop.Y),float(s->crop.Width),float(s->crop.Height),Gdiplus::UnitPixel);break;
            case CLAY_RENDER_COMMAND_TYPE_TEXT:{auto& t=c.renderData.text;drawText(g,std::string(t.stringContents.chars,t.stringContents.length),rect,t.fontSize,color(t.textColor),t.fontId!=0);break;}
            case CLAY_RENDER_COMMAND_TYPE_CUSTOM:drawWidget(s,g,*static_cast<Widget*>(c.renderData.custom.customData),b);break;
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START:clips.push_back(g.Save());g.SetClip(rect,Gdiplus::CombineModeIntersect);break;
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:if(!clips.empty()){g.Restore(clips.back());clips.pop_back();}break;
            default:break;
            }
        }
        if(s->page){auto data=Clay_GetScrollContainerData(id(91000+s->page*3+s->file));if(data.found&&data.contentDimensions.height>data.scrollContainerDimensions.height){auto b=s->content;float h=b.height*b.height/data.contentDimensions.height;float y=b.y+(-data.scrollPosition->y)*(b.height-h)/(data.contentDimensions.height-b.height);fill(g,{b.x+b.width-4,y,3,h},Gdiplus::Color(194,183,165),2);}}
        Gdiplus::Graphics out(dc);out.DrawImage(&buffer,0,0);
    }EndPaint(s->window,&ps);
}
inline void redraw(State* s) { InvalidateRect(s->window,nullptr,FALSE); }
inline void setNativeCombo(State* s,int token,int selection) {
    int n=token-10000;SendMessageW(GetDlgItem(s->window,n),CB_SETCURSEL,selection,0);
    DefSubclassProc(s->window,WM_COMMAND,MAKEWPARAM(n,CBN_SELCHANGE),reinterpret_cast<LPARAM>(GetDlgItem(s->window,n)));
}
inline void slider(State* s,int token,float x,int delta=0) {
    int n=token-10000;auto c=GetDlgItem(s->window,n);auto w=find(s,token);if(!w)return;
    int lo=int(SendMessageW(c,TBM_GETRANGEMIN,0,0)),hi=int(SendMessageW(c,TBM_GETRANGEMAX,0,0));
    int pos=delta?int(SendMessageW(c,TBM_GETPOS,0,0))+delta:int(std::lround(lo+std::clamp((x-w->bounds.x-8)/(w->bounds.width-56),0.f,1.f)*(hi-lo)));
    pos=std::clamp(pos,lo,hi);SendMessageW(c,TBM_SETPOS,TRUE,pos);DefSubclassProc(s->window,WM_HSCROLL,MAKEWPARAM(TB_THUMBTRACK,pos),reinterpret_cast<LPARAM>(c));
}
inline void popup(State* s,Widget w) {
    s->choices.clear();s->popup=w.token;s->popupAnchor=w.bounds;s->popupSelection=0;
    if(w.token>=10000){auto c=GetDlgItem(s->window,w.token-10000);int count=int(SendMessageW(c,CB_GETCOUNT,0,0));
        for(int i=0;i<count;++i){auto len=SendMessageW(c,CB_GETLBTEXTLEN,i,0);if(len<0||len>32767)continue;std::wstring str(size_t(len)+1,L'\0');SendMessageW(c,CB_GETLBTEXT,i,reinterpret_cast<LPARAM>(str.data()));str.resize(len);s->choices.push_back(toUtf8(str));}
        s->popupSelection=int(SendMessageW(c,CB_GETCURSEL,0,0));
    }else{auto& o=s->configuration->options[w.token-200];s->choices=o.choices;
        auto it=std::find(s->choices.begin(),s->choices.end(),o.value);if(it==s->choices.end()){s->choices.push_back(o.value);s->popupSelection=int(s->choices.size()-1);}else s->popupSelection=int(it-s->choices.begin());}
    s->popupSelection=std::clamp(s->popupSelection,0,std::max(0,int(s->choices.size())-1));s->popupStart=std::clamp(s->popupSelection-4,0,std::max(0,int(s->choices.size())-8));
    if(s->choices.empty())s->popup=0;
}
inline void selectPopup(State* s,int index){
    if(index<0||index>=int(s->choices.size()))return;
    if(s->popup>=10000)setNativeCombo(s,s->popup,index);else s->configuration->options[s->popup-200].value=s->choices[index];
    s->focus=s->popup;s->popup=0;s->error.clear();
}
inline void activate(State* s,int token) {
    if(token==1){try{s->configuration->save();}catch(const std::exception& e){s->error=e.what();redraw(s);return;}DefSubclassProc(s->window,WM_COMMAND,IDOK,0);return;}
    if(token==2){DefSubclassProc(s->window,WM_COMMAND,IDCANCEL,0);return;}
    if(token==3){s->error.clear();if(!s->page)DefSubclassProc(s->window,WM_COMMAND,3,0);else for(auto& o:s->configuration->options)if(o.file==s->file)o.value=o.fallback;redraw(s);return;}
    if(token==10||token==11){s->page=token-10;s->popup=0;redraw(s);return;}
    if(token>=20&&token<=22){s->file=token-20;s->popup=0;redraw(s);return;}
    if(token>=30000){selectPopup(s,token-30000);redraw(s);return;}
    auto found=find(s,token);if(!found)return;auto w=*found;
    if(w.kind==WidgetKind::Toggle){
        if(token>=10000){auto c=GetDlgItem(s->window,token-10000);SendMessageW(c,BM_SETCHECK,w.active?BST_UNCHECKED:BST_CHECKED,0);DefSubclassProc(s->window,WM_COMMAND,MAKEWPARAM(token-10000,BN_CLICKED),reinterpret_cast<LPARAM>(c));}
        else s->configuration->options[token-200].value=w.active?"false":"true";
    }else if(w.kind==WidgetKind::Combo)popup(s,w);
    else if(w.kind==WidgetKind::Number){s->selectAll=true;s->caret=w.value.size();}
    s->error.clear();redraw(s);
}
inline void focusNext(State* s,bool reverse) {
    std::vector<int> order;for(auto& w:s->widgets)if(w.kind!=WidgetKind::Menu)order.push_back(w.token);if(order.empty())return;
    auto it=std::find(order.begin(),order.end(),s->focus);int i=it==order.end()?(reverse?0:-1):int(it-order.begin());
    s->focus=order[(i+int(order.size())+(reverse?-1:1))%order.size()];s->selectAll=true;
    auto w=find(s,s->focus);if(w&&w->inContent){auto data=Clay_GetScrollContainerData(id(91000+s->page*3+s->file));if(data.found){float margin=s->page?20.f:0.f;if(w->bounds.y-margin<s->content.y)data.scrollPosition->y+=s->content.y-w->bounds.y+margin;else if(w->bounds.y+w->bounds.height+margin>s->content.y+s->content.height)data.scrollPosition->y-=w->bounds.y+w->bounds.height+margin-s->content.y-s->content.height;}}
    if(w)s->caret=w->value.size();redraw(s);
}
inline bool scrollBar(State* s,float y,bool begin=false) {
    Clay_SetCurrentContext(s->context);auto d=Clay_GetScrollContainerData(id(91000+s->page*3+s->file));
    if(!d.found||d.contentDimensions.height<=s->content.height)return false;
    auto b=s->content;float thumb=b.height*b.height/d.contentDimensions.height;
    float top=b.y+(-d.scrollPosition->y)*(b.height-thumb)/(d.contentDimensions.height-b.height);
    if(begin)s->scrollGrab=(y>=top&&y<=top+thumb)?y-top:thumb/2;
    d.scrollPosition->y=-std::clamp((y-b.y-s->scrollGrab)/(b.height-thumb),0.f,1.f)*(d.contentDimensions.height-b.height);return true;
}
inline void clipboard(State* s,UINT key) {
    auto& value=s->configuration->options[s->focus-200].value;
    if(!OpenClipboard(s->window))return;
    if(key=='V'){
        if(auto data=GetClipboardData(CF_UNICODETEXT)){if(auto* input=static_cast<const wchar_t*>(GlobalLock(data))){
            std::wstring wide(input);GlobalUnlock(data);
            auto pasted=toUtf8(wide);if(!pasted.empty()&&pasted.size()<=10&&pasted.find_first_not_of("0123456789")==std::string::npos){
                if(s->selectAll){value.clear();s->caret=0;}s->caret=std::min(s->caret,value.size());
                if(value.size()+pasted.size()<=10){value.insert(s->caret,pasted);s->caret+=pasted.size();s->selectAll=false;s->error.clear();}
            }
        }}
    }else if(s->selectAll){
        auto wide=toWide(value);auto bytes=(wide.size()+1)*sizeof(wchar_t);auto data=GlobalAlloc(GMEM_MOVEABLE,bytes);
        if(data){if(auto buffer=GlobalLock(data)){std::memcpy(buffer,wide.c_str(),bytes);GlobalUnlock(data);EmptyClipboard();if(!SetClipboardData(CF_UNICODETEXT,data))GlobalFree(data);else if(key=='X'){value.clear();s->caret=0;s->selectAll=false;}}else GlobalFree(data);}
    }
    CloseClipboard();redraw(s);
}
inline void edit(State* s,wchar_t ch) {
    if(s->focus<200||s->focus>=int(200+s->configuration->options.size()))return;auto& o=s->configuration->options[s->focus-200];if(o.kind!=Kind::Number)return;
    auto& value=o.value;s->caret=std::min(s->caret,value.size());
    if(ch==8){if(s->selectAll)value.clear();else if(s->caret){value.erase(--s->caret,1);}s->selectAll=false;}
    else if(ch>='0'&&ch<='9'){if(s->selectAll){value.clear();s->caret=0;}s->selectAll=false;if(value.size()<10)value.insert(s->caret++,1,char(ch));}
    s->error.clear();redraw(s);
}
inline void initialize(State* s){
    s->configuration=std::make_unique<Configuration>();loadLogo(s);
    HDC dc=GetDC(s->window);s->scale=GetDeviceCaps(dc,LOGPIXELSX)/96.f;ReleaseDC(s->window,dc);
    MONITORINFO monitor{sizeof(monitor)};GetMonitorInfoW(MonitorFromWindow(s->window,MONITOR_DEFAULTTONEAREST),&monitor);
    float logicalH=710,logicalW=530+logicalH*(s->logo?float(s->crop.Width)/s->crop.Height:.76f);
    s->scale=std::min({s->scale,(monitor.rcWork.right-monitor.rcWork.left-32)/logicalW,(monitor.rcWork.bottom-monitor.rcWork.top-64)/logicalH});
    RECT r{0,0,LONG(std::lround(logicalW*s->scale)),LONG(std::lround(logicalH*s->scale))};AdjustWindowRectEx(&r,DWORD(GetWindowLongPtrW(s->window,GWL_STYLE)),FALSE,DWORD(GetWindowLongPtrW(s->window,GWL_EXSTYLE)));
    SetWindowPos(s->window,nullptr,monitor.rcWork.left+(monitor.rcWork.right-monitor.rcWork.left-(r.right-r.left))/2,monitor.rcWork.top+(monitor.rcWork.bottom-monitor.rcWork.top-(r.bottom-r.top))/2,r.right-r.left,r.bottom-r.top,SWP_NOZORDER);
    EnumChildWindows(s->window,[](HWND child,LPARAM)->BOOL{ShowWindow(child,SW_HIDE);return TRUE;},0);
    // Hidden backend controls never participate in tab order or dialog keyboard navigation.
    for(HWND child=GetWindow(s->window,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT))SetWindowLongPtrW(child,GWL_STYLE,GetWindowLongPtrW(child,GWL_STYLE)&~WS_TABSTOP);
    SetWindowTextW(s->window,L"Tomb Raider: Anniversary - Settings");
    s->arena.resize(Clay_MinMemorySize());s->context=Clay_Initialize(Clay_CreateArenaWithCapacityAndMemory(s->arena.size(),s->arena.data()),{logicalW,logicalH},{clayError,s});
    Clay_SetMeasureTextFunction(measure,s);s->ready=true;SetFocus(s->window);SetTimer(s->window,700,200,nullptr);redraw(s);
}
inline LRESULT CALLBACK procedure(HWND window,UINT message,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR data){
    auto* s=reinterpret_cast<State*>(data);
    if(message==LayoutMessage){initialize(s);return 0;}
    if(message==WM_NCDESTROY){KillTimer(window,700);RemoveWindowSubclass(window,procedure,700);delete s;return DefSubclassProc(window,message,wp,lp);}
    if(!s->ready)return DefSubclassProc(window,message,wp,lp);
    switch(message){
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:paint(s);return 0;
    case WM_TIMER:if(wp==700){redraw(s);return 0;}break;
    case WM_SIZE:redraw(s);return 0;
    case WM_GETDLGCODE:return DLGC_WANTALLKEYS|DLGC_WANTCHARS|DLGC_WANTARROWS|DLGC_WANTTAB;
    case WM_COMMAND:if(LOWORD(wp)>=1&&LOWORD(wp)<=3){activate(s,LOWORD(wp));return 0;}break;
    case WM_CLOSE:activate(s,2);return 0;
    case WM_MOUSEMOVE:{s->mouseX=GET_X_LPARAM(lp)/s->scale;s->mouseY=GET_Y_LPARAM(lp)/s->scale;if(s->drag==-1)scrollBar(s,s->mouseY);else if(s->drag)slider(s,s->drag,s->mouseX);TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window,0};TrackMouseEvent(&track);redraw(s);return 0;}
    case WM_MOUSELEAVE:s->mouseX=s->mouseY=-1;redraw(s);return 0;
    case WM_LBUTTONDOWN:{SetFocus(window);s->mouseX=GET_X_LPARAM(lp)/s->scale;s->mouseY=GET_Y_LPARAM(lp)/s->scale;if(!s->popup&&s->page&&s->mouseX>=s->content.x+s->content.width-10&&contains(s->content,s->mouseX,s->mouseY)&&scrollBar(s,s->mouseY,true)){s->drag=-1;s->down=true;SetCapture(window);redraw(s);return 0;}auto w=hit(s,s->mouseX,s->mouseY);if(!w){s->popup=0;redraw(s);return 0;}int token=w->token;s->focus=token;s->down=true;SetCapture(window);if(w->kind==WidgetKind::Slider){s->drag=token;slider(s,token,s->mouseX);}else if(w->kind==WidgetKind::Number){s->caret=w->value.size();s->selectAll=true;}redraw(s);return 0;}
    case WM_LBUTTONUP:{auto w=hit(s,GET_X_LPARAM(lp)/s->scale,GET_Y_LPARAM(lp)/s->scale);int token=w?w->token:0;bool invoke=s->down&&!s->drag&&token==s->focus;s->down=false;s->drag=0;ReleaseCapture();if(invoke){activate(s,token);return 0;}redraw(s);return 0;}
    case WM_CAPTURECHANGED:s->down=false;s->drag=0;return 0;
    case WM_MOUSEWHEEL:{int delta=GET_WHEEL_DELTA_WPARAM(wp);if(s->popup){s->popupStart=std::clamp(s->popupStart+(delta>0?-1:1),0,std::max(0,int(s->choices.size())-8));}else{POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};ScreenToClient(window,&p);Clay_SetCurrentContext(s->context);Clay_SetPointerState({p.x/s->scale,p.y/s->scale},false);Clay_UpdateScrollContainers(false,{0,float(delta)/WHEEL_DELTA*3},.016f);}redraw(s);return 0;}
    case WM_CHAR:if(wp!=13&&wp!=9&&wp!=27&&wp!=32)edit(s,wchar_t(wp));return 0;
    case WM_KEYDOWN:{
        if(wp==VK_ESCAPE){if(s->popup){s->popup=0;redraw(s);}else activate(s,2);return 0;}
        if(s->popup){if(wp==VK_RETURN||wp==VK_SPACE){selectPopup(s,s->popupSelection);}else if(wp==VK_UP||wp==VK_DOWN||wp==VK_HOME||wp==VK_END){int n=int(s->choices.size());s->popupSelection=wp==VK_HOME?0:wp==VK_END?n-1:std::clamp(s->popupSelection+(wp==VK_DOWN?1:-1),0,n-1);s->popupStart=std::clamp(s->popupSelection-4,0,std::max(0,n-8));}else if(wp==VK_TAB){s->popup=0;focusNext(s,GetKeyState(VK_SHIFT)<0);}redraw(s);return 0;}
        if(wp==VK_TAB){focusNext(s,GetKeyState(VK_SHIFT)<0);return 0;}
        auto w=find(s,s->focus);
        if(w&&w->kind==WidgetKind::Number){auto& value=s->configuration->options[s->focus-200].value;s->caret=std::min(s->caret,value.size());if((wp=='V'||wp=='C'||wp=='X')&&GetKeyState(VK_CONTROL)<0){clipboard(s,UINT(wp));return 0;}else if(wp=='A'&&GetKeyState(VK_CONTROL)<0)s->selectAll=true;else if(wp==VK_HOME){s->caret=0;s->selectAll=false;}else if(wp==VK_END){s->caret=value.size();s->selectAll=false;}else if(wp==VK_LEFT||wp==VK_RIGHT){s->caret=wp==VK_LEFT?(s->caret?s->caret-1:0):std::min(s->caret+1,value.size());s->selectAll=false;}else if(wp==VK_DELETE){if(s->selectAll)value.clear();else if(s->caret<value.size())value.erase(s->caret,1);s->selectAll=false;}else if(wp==VK_RETURN){activate(s,1);return 0;}redraw(s);return 0;}
        if(w&&(wp==VK_LEFT||wp==VK_RIGHT)&&w->kind==WidgetKind::Slider){slider(s,w->token,0,wp==VK_RIGHT?1:-1);redraw(s);return 0;}
        if(w&&(wp==VK_DOWN||wp==VK_UP)&&w->kind==WidgetKind::Combo){popup(s,*w);redraw(s);return 0;}
        if(wp==VK_RETURN||wp==VK_SPACE){activate(s,w?w->token:1);return 0;}
        return 0;
    }
    }return DefSubclassProc(window,message,wp,lp);
}
inline LRESULT CALLBACK observe(int code,WPARAM wp,LPARAM lp){
    if(code>=0){auto* event=reinterpret_cast<CWPSTRUCT*>(lp);if(event->message==WM_INITDIALOG&&GetDlgItem(event->hwnd,1003)&&GetDlgItem(event->hwnd,1047)){
        auto* s=new State();s->window=event->hwnd;if(SetWindowSubclass(event->hwnd,procedure,700,reinterpret_cast<DWORD_PTR>(s)))PostMessageW(event->hwnd,LayoutMessage,0,0);else delete s;
        if(hook){UnhookWindowsHookEx(hook);hook=nullptr;}
    }}return CallNextHookEx(nullptr,code,wp,lp);
}
inline void install(){
    int count=0;auto args=CommandLineToArgvW(GetCommandLineW(),&count);bool setup=false;if(args){for(int i=1;i<count;++i)setup|=_wcsicmp(args[i],L"-setup")==0;LocalFree(args);}if(!setup)return;
    Gdiplus::GdiplusStartupInput input;if(Gdiplus::GdiplusStartup(&gdiplusToken,&input,nullptr)!=Gdiplus::Ok)return;
    hook=SetWindowsHookExW(WH_CALLWNDPROC,observe,nullptr,GetCurrentThreadId());
}
}

