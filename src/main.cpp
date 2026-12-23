#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <fontconfig/fontconfig.h>
#include <curl/curl.h>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fstream>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <iterator>
#include <array>
#include <cstdint>
#include <limits>
#include <cerrno>
#include <sstream>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <thread>
#include <mutex>
#include <deque>
#include <atomic>

namespace {
constexpr int START_W=960, START_H=720, MARGIN=10;
int FONT_SIZE=16, CODE_SIZE=14;
int ZOOM_PERCENT=100;
constexpr int LINE_GAP=6, BLOCK_GAP=15, IMAGE_BLOCK_GAP=30, SCROLL_STEP=54, HEADER_H=42;
constexpr const char *BG="#000000", *FG="#eeeeee", *MUTED="#777777";
enum class Kind { Paragraph, Heading, Code, Quote, List, Rule, Table, Image };
struct Block {
 Block()=default; Block(Kind k):kind(k){}
 Kind kind{}; std::string text, lang, url, alt, title;
 int level=0, indent=0, list_number=1, image_width=0, image_height=0;
 bool ordered=false, task=false, task_done=false;
 std::vector<std::vector<std::string>> cells;
 std::vector<int> alignments;
};
struct Image {
 int w=0,h=0; std::vector<unsigned char> rgba;
 std::unordered_map<uint64_t,XImage*> scaled;
};
struct Span {
 std::string text, href; XftColor *color=nullptr; XftFont *font=nullptr;
 Image *image_ptr=nullptr; int image_w=0,image_h=0;
 int x=0,w=0,start=0; bool underline=false,strike=false,is_image=false;
};
struct VisualLine {
 std::string text; int y=0,height=0,block=-1,code_line=0,image_w=0,image_h=0;
 bool code=false,image=false,table_row=false,table_header=false;int selectable_start=0; std::vector<Span> spans; std::vector<std::string> table_cells; std::vector<std::vector<Span>> table_spans; std::vector<int> table_widths,table_alignments;
};
struct Match { int line=0, pos=0, len=0; };
struct ParsedBatch { std::vector<Block> blocks; std::unordered_map<std::string,std::string> refs; bool has_refs=false; };
struct CurlBuffer { std::vector<unsigned char> bytes; size_t limit=64u*1024u*1024u; };
static size_t curl_write(void *ptr,size_t size,size_t nmemb,void *userdata){
 auto *out=static_cast<CurlBuffer*>(userdata);
 if(size&&nmemb>SIZE_MAX/size)return 0;
 size_t n=size*nmemb;
 if(n>out->limit-out->bytes.size())return 0;
 const auto *p=static_cast<const unsigned char*>(ptr);
 out->bytes.insert(out->bytes.end(),p,p+n);
 return n;
}
static std::string download_image_temp(const std::string&url){
 static const bool curl_ready=curl_global_init(CURL_GLOBAL_DEFAULT)==CURLE_OK;
 if(!curl_ready)return {};
 CURL *curl=curl_easy_init();if(!curl)return {};
 CurlBuffer buffer;
 curl_easy_setopt(curl,CURLOPT_URL,url.c_str());
 curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,curl_write);
 curl_easy_setopt(curl,CURLOPT_WRITEDATA,&buffer);
 curl_easy_setopt(curl,CURLOPT_FOLLOWLOCATION,1L);
 curl_easy_setopt(curl,CURLOPT_MAXREDIRS,5L);
 curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT,8L);
 curl_easy_setopt(curl,CURLOPT_TIMEOUT,25L);
 curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);
 curl_easy_setopt(curl,CURLOPT_FAILONERROR,1L);
 curl_easy_setopt(curl,CURLOPT_USERAGENT,"X11MD/1.0");
 curl_easy_setopt(curl,CURLOPT_ACCEPT_ENCODING,"");
#if LIBCURL_VERSION_NUM >= 0x075500
 curl_easy_setopt(curl,CURLOPT_PROTOCOLS_STR,"http,https");
 curl_easy_setopt(curl,CURLOPT_REDIR_PROTOCOLS_STR,"http,https");
#else
 curl_easy_setopt(curl,CURLOPT_PROTOCOLS,CURLPROTO_HTTP|CURLPROTO_HTTPS);
 curl_easy_setopt(curl,CURLOPT_REDIR_PROTOCOLS,CURLPROTO_HTTP|CURLPROTO_HTTPS);
#endif
 CURLcode result=curl_easy_perform(curl);curl_easy_cleanup(curl);
 if(result!=CURLE_OK||buffer.bytes.empty())return {};
 char name[]="/tmp/x11md-image-XXXXXX";int fd=mkstemp(name);if(fd<0)return {};
 size_t off=0;bool ok=true;
 while(off<buffer.bytes.size()){
  ssize_t n=write(fd,buffer.bytes.data()+off,buffer.bytes.size()-off);
  if(n<0&&errno==EINTR)continue;
  if(n<=0){ok=false;break;}
  off+=(size_t)n;
 }
 if(close(fd)!=0)ok=false;
 if(!ok){unlink(name);return {};}
 return name;
}
static std::string trim(std::string s){size_t a=0,b=s.size();while(a<b&&std::isspace((unsigned char)s[a]))++a;while(b>a&&std::isspace((unsigned char)s[b-1]))--b;return s.substr(a,b-a);}
static bool starts(std::string_view s,std::string_view p){return s.size()>=p.size()&&s.substr(0,p.size())==p;}
static bool blank(std::string_view s){for(unsigned char c:s)if(!std::isspace(c))return false;return true;}
static std::vector<std::string> split_cells(std::string s){if(!s.empty()&&s.front()=='|')s.erase(s.begin());if(!s.empty()&&s.back()=='|')s.pop_back();std::vector<std::string> v;std::string cur;bool esc=false;for(char c:s){if(c=='|'&&!esc){v.push_back(trim(cur));cur.clear();}else cur+=c;esc=(c=='\\'&&!esc);}v.push_back(trim(cur));return v;}
static bool table_sep(std::string_view s){auto c=split_cells(std::string(s));if(c.empty())return false;for(auto &x:c){x=trim(x);if(x.size()<3)return false;for(char q:x)if(q!='-'&&q!=':'&&q!=' ')return false;}return true;}
static std::string normalize_ref(std::string s){s=trim(std::move(s));std::transform(s.begin(),s.end(),s.begin(),[](unsigned char c){return (char)std::tolower(c);});return s;}
static bool parse_image_target(std::string_view t,std::string&alt,std::string&url,std::string&title){if(!starts(t,"!["))return false;size_t rb=t.find("](",2);if(rb==std::string_view::npos)return false;size_t z=rb+2;int depth=0;char quote=0;for(;z<t.size();++z){char c=t[z];if(quote){if(c==quote&&(!z||t[z-1]!='\\'))quote=0;continue;}if(c=='\''||c=='\"'){quote=c;continue;}if(c=='(')++depth;else if(c==')'){if(depth==0)break;--depth;}}if(z>=t.size())return false;alt=std::string(t.substr(2,rb-2));std::string dest=trim(std::string(t.substr(rb+2,z-rb-2)));if(!dest.empty()&&dest.front()=='<'){size_t e=dest.find('>');if(e!=std::string::npos){url=dest.substr(1,e-1);title=trim(dest.substr(e+1));}else url=dest;}else{size_t sp=dest.find_first_of(" \t");url=dest.substr(0,sp);if(sp!=std::string::npos)title=trim(dest.substr(sp+1));}if(title.size()>=2&&((title.front()=='\"'&&title.back()=='\"')||(title.front()=='\''&&title.back()=='\'')||(title.front()=='('&&title.back()==')')))title=title.substr(1,title.size()-2);return !url.empty();}
static bool parse_inline_image_at(std::string_view v,size_t start,std::string&alt,std::string&url,std::string&title,size_t&end){
 if(start+2>v.size()||v[start]!='!'||v[start+1]!='[')return false;
 size_t rb=v.find("](",start+2);if(rb==std::string_view::npos)return false;
 size_t z=rb+2;int depth=0;char quote=0;bool angle=false;
 for(;z<v.size();++z){char c=v[z];if(quote){if(c==quote&&(z==0||v[z-1]!='\\'))quote=0;continue;}if(c=='\''||c=='\"'){quote=c;continue;}if(c=='<'&&z==rb+2){angle=true;continue;}if(c=='>'&&angle){angle=false;continue;}if(angle)continue;if(c=='(')++depth;else if(c==')'){if(depth==0)break;--depth;}}
 if(z>=v.size())return false;
 alt=std::string(v.substr(start+2,rb-start-2));std::string dest=trim(std::string(v.substr(rb+2,z-rb-2)));
 if(!dest.empty()&&dest.front()=='<'){size_t e=dest.find('>');if(e!=std::string::npos){url=dest.substr(1,e-1);title=trim(dest.substr(e+1));}else url=dest;}
 else{size_t sp=dest.find_first_of(" \t");url=dest.substr(0,sp);if(sp!=std::string::npos)title=trim(dest.substr(sp+1));}
 if(title.size()>=2&&((title.front()=='\"'&&title.back()=='\"')||(title.front()=='\''&&title.back()=='\'')||(title.front()=='('&&title.back()==')')))title=title.substr(1,title.size()-2);
 end=z+1;return !url.empty();
}
static std::string html_attr(std::string_view tag,std::string_view name){std::string low(tag);std::transform(low.begin(),low.end(),low.begin(),[](unsigned char c){return (char)std::tolower(c);});std::string key=std::string(name)+"=";size_t p=low.find(key);if(p==std::string::npos)return {};p+=key.size();if(p<tag.size()&&(tag[p]=='\''||tag[p]=='\"')){char q=tag[p++];size_t z=tag.find(q,p);return std::string(tag.substr(p,z==std::string_view::npos?tag.size()-p:z-p));}size_t z=tag.find_first_of(" \t/>",p);return std::string(tag.substr(p,z==std::string_view::npos?tag.size()-p:z-p));}
static std::vector<Block> parse_markdown(std::string_view src,std::unordered_map<std::string,std::string>*refs=nullptr){
 std::vector<Block>out;size_t p=0;auto line_at=[&](size_t q){size_t e=src.find('\n',q);if(e==std::string_view::npos)e=src.size();std::string s(src.substr(q,e-q));if(!s.empty()&&s.back()=='\r')s.pop_back();return std::pair{s,e};};
 auto is_rule=[](std::string_view v){std::string t;for(char c:v)if(!std::isspace((unsigned char)c))t+=c;if(t.size()<3)return false;return t.find_first_not_of(t[0])==std::string::npos&&(t[0]=='-'||t[0]=='*'||t[0]=='_');};
 auto hard_break=[](std::string_view v){size_t end=v.size();while(end&&(v[end-1]==' '||v[end-1]=='\t'))--end;return (v.size()-end)>=2||(end&&v[end-1]=='\\');};
 auto fence_info=[](std::string_view v,char&fc,int&flen,std::string&info){size_t n=0;while(n<v.size()&&v[n]==' ')++n;if(n>3||n>=v.size()||(v[n]!='`'&&v[n]!='~'))return false;fc=v[n];size_t j=n;while(j<v.size()&&v[j]==fc)++j;if(j-n<3)return false;flen=(int)(j-n);info=trim(std::string(v.substr(j)));return true;};
 auto list_marker=[](std::string_view v,int&indent,bool&ordered,int&number,size_t&content){size_t n=0;while(n<v.size()&&v[n]==' ')++n;if(n>3)return false;indent=(int)n;ordered=false;number=1;content=n;if(n>=v.size())return false;if((v[n]=='-'||v[n]=='+'||v[n]=='*')&&n+1<v.size()&&std::isspace((unsigned char)v[n+1])){content=n+2;return true;}size_t j=n;while(j<v.size()&&std::isdigit((unsigned char)v[j])&&j-n<9)++j;if(j>n&&j+1<v.size()&&(v[j]=='.'||v[j]==')')&&std::isspace((unsigned char)v[j+1])){ordered=true;try{number=std::stoi(std::string(v.substr(n,j-n)));}catch(...){number=1;}content=j+2;return true;}return false;};
 while(p<src.size()){
  auto [line,e]=line_at(p);p=e<src.size()?e+1:e;if(blank(line))continue;std::string t=trim(line);
  // Reference definitions (CommonMark) are collected before inline rendering.
  if(refs&&t.size()>4&&t[0]=='['){size_t c=t.find("]:" );if(c!=std::string::npos){std::string label=normalize_ref(t.substr(1,c-1));std::string dest=trim(t.substr(c+2));if(!label.empty()&&!dest.empty()){if(dest.front()=='<'){size_t z=dest.find('>');if(z!=std::string::npos)dest=dest.substr(1,z-1);}else{size_t z=dest.find_first_of(" \t");if(z!=std::string::npos)dest.resize(z);}(*refs)[label]=dest;continue;}}}
  char fc=0;int flen=0;std::string info;if(fence_info(line,fc,flen,info)){std::string body;while(p<src.size()){auto [l,z]=line_at(p);std::string q=trim(l);size_t n=0;while(n<q.size()&&q[n]==fc)++n;p=z<src.size()?z+1:z;if(n>=(size_t)flen&&trim(q.substr(n)).empty())break;body+=l;body+='\n';}if(!body.empty())body.pop_back();Block b{Kind::Code};b.text=std::move(body);b.lang=info;out.push_back(std::move(b));continue;}
  // Four-space/tab indented code blocks.
  if(starts(line,"    ")||starts(line,"\t")){Block b{Kind::Code};b.lang="";std::string current=line;while(true){if(starts(current,"\t"))b.text+=current.substr(1);else if(starts(current,"    "))b.text+=current.substr(4);else if(blank(current)){}else break;b.text+='\n';if(p>=src.size())break;auto [next,z]=line_at(p);p=z<src.size()?z+1:z;if(blank(next)){b.text+='\n';if(p>=src.size())break;auto [after,az]=line_at(p);if(starts(after,"    ")||starts(after,"\t")){current=std::move(after);p=az<src.size()?az+1:az;continue;}break;}if(starts(next,"    ")||starts(next,"\t")){current=std::move(next);continue;}break;}while(!b.text.empty()&&b.text.back()=='\n')b.text.pop_back();out.push_back(std::move(b));continue;}
  // Standalone Markdown image and basic HTML <img> elements.
  {std::string alt,url,title;if(parse_image_target(t,alt,url,title)){Block b{Kind::Image};b.alt=alt;b.url=url;b.title=title;size_t a=t.find("{",t.find(')'));if(a!=std::string::npos){std::string attrs=t.substr(a+1);auto val=[&](const char*k){size_t z=attrs.find(k);if(z==std::string::npos)return 0;z+=std::strlen(k);while(z<attrs.size()&&(attrs[z]=='='||attrs[z]==' '))++z;return std::atoi(attrs.c_str()+z);};b.image_width=val("width");b.image_height=val("height");}out.push_back(std::move(b));continue;}
   if(starts(t,"<img")||starts(t,"<IMG")){size_t z=t.find('>');if(z!=std::string::npos){std::string_view tag(t.data(),z+1);Block b{Kind::Image};b.url=html_attr(tag,"src");b.alt=html_attr(tag,"alt");b.title=html_attr(tag,"title");b.image_width=std::atoi(html_attr(tag,"width").c_str());b.image_height=std::atoi(html_attr(tag,"height").c_str());if(!b.url.empty()){out.push_back(std::move(b));continue;}}}}
  int h=0;while(h<6&&h<(int)line.size()&&line[(size_t)h]=='#')++h;if(h&&h<(int)line.size()&&std::isspace((unsigned char)line[(size_t)h])){std::string hd=trim(line.substr((size_t)h));while(!hd.empty()&&hd.back()=='#')hd.pop_back();Block b{Kind::Heading};b.level=h;b.text=trim(hd);out.push_back(std::move(b));continue;}
  // Setext headings: a paragraph followed by === or ---.
  if(p<src.size()){auto [nxt,ne]=line_at(p);std::string nt=trim(nxt);if(nt.size()>=1&&(nt.find_first_not_of('=')==std::string::npos||nt.find_first_not_of('-')==std::string::npos)){Block b{Kind::Heading};b.level=nt[0]=='='?1:2;b.text=t;out.push_back(std::move(b));p=ne<src.size()?ne+1:ne;continue;}}
  if(is_rule(t)){out.push_back({Kind::Rule});continue;}
  if(starts(t,">")){std::string q;while(true){std::string part=trim(line);while(!part.empty()&&part.front()=='>'){part.erase(part.begin());if(!part.empty()&&part.front()==' ')part.erase(part.begin());}if(!q.empty())q+=' ';q+=part;if(p>=src.size())break;auto [next,z]=line_at(p);if(!starts(trim(next),">"))break;p=z<src.size()?z+1:z;line=std::move(next);}Block b{Kind::Quote};b.text=std::move(q);out.push_back(std::move(b));continue;}
  int indent=0,num=1;bool ordered=false;size_t content=0;if(list_marker(line,indent,ordered,num,content)){Block b{Kind::List};b.indent=indent;b.ordered=ordered;b.list_number=num;b.text=trim(line.substr(content));if(starts(b.text,"[ ] ")||starts(b.text,"[x] ")||starts(b.text,"[X] ")){b.task=true;b.task_done=b.text[1]!=' ';b.text=trim(b.text.substr(4));}out.push_back(std::move(b));continue;}
  // GFM table: header row followed by a delimiter row; colon controls alignment.
  if(p<src.size()&&line.find('|')!=std::string::npos){auto [sep,z]=line_at(p);auto cells=split_cells(line),sc=split_cells(sep);if(!sc.empty()&&table_sep(sep)){Block b{Kind::Table};b.cells.push_back(cells);for(auto&c:sc){c=trim(c);int a=0;bool left=!c.empty()&&c.front()==':',right=!c.empty()&&c.back()==':';if(left&&right)a=1;else if(right)a=2;b.alignments.push_back(a);}p=z<src.size()?z+1:z;while(p<src.size()){auto [r,re]=line_at(p);if(blank(r)||r.find('|')==std::string::npos)break;b.cells.push_back(split_cells(r));p=re<src.size()?re+1:re;}out.push_back(std::move(b));continue;}}
  // Preserve supported inline HTML and let the inline parser apply its semantics.
  std::string para=t;bool previous_hard_break=hard_break(line);if(previous_hard_break&&!para.empty()&&para.back()=='\\')para.pop_back();while(p<src.size()){auto [l,z]=line_at(p);std::string q=trim(l);int li=0,ln=1;bool lo=false;size_t lc=0;char ff=0;int fl=0;std::string fi;if(blank(l)||fence_info(l,ff,fl,fi)||list_marker(l,li,lo,ln,lc)||starts(q,">")||is_rule(q)||starts(q,"# ")||starts(q,"<h1")||starts(q,"<h2")||starts(q,"<p>")||starts(q,"<div")||starts(q,"<table"))break;
   // Don't absorb a Setext underline into the preceding paragraph.
   if(!q.empty()&&(q.find_first_not_of('=')==std::string::npos||q.find_first_not_of('-')==std::string::npos))break;
   bool current_hard_break=hard_break(l);if(current_hard_break&&!q.empty()&&q.back()=='\\')q.pop_back();para+=previous_hard_break?'\n':' ';para+=q;previous_hard_break=current_hard_break;p=z<src.size()?z+1:z;
  }
  // Simple HTML block wrappers are stripped by the inline formatter; keep the text as a paragraph.
  Block b{Kind::Paragraph};b.text=std::move(para);out.push_back(std::move(b));
 }
 return out;
}

struct App {
 Display*d=nullptr;int screen=0;Window win=0;Pixmap back=0;int back_w=0,back_h=0;GC gc=0;XftDraw*draw=nullptr;XftFont*font=nullptr,*bold=nullptr,*italic=nullptr,*codefont=nullptr;std::array<XftFont*,6> heading_fonts{};XftColor fg{},muted{},white{},red{},green{},blue{},yellow{},cyan{},purple{},selection{};
 Atom wm_delete{},utf8{},clipboard{},targets{},text_atom{},primary{};int width=START_W,height=START_H,scroll=0,content_h=0;bool running=true,selecting=false,search_active=false,drag_scroll=false,case_insensitive=true;int drag_y=0,drag_scroll_start=0,press_x=0,press_y=0;std::string pressed_link;
 std::vector<Block>blocks;std::vector<VisualLine>lines;std::vector<Match>matches;std::unordered_map<std::string,std::string>references;std::string query,document,source_path,source_fallback;std::filesystem::path image_base;int match_index=-1,sel_a=-1,sel_b=-1,sel_char_a=-1,sel_char_b=-1,drag_line=-1;std::unordered_map<std::string,Image>images;
 int wake_pipe[2]{-1,-1}; std::thread loader; std::vector<std::thread> retired_loaders; std::atomic<uint64_t> load_generation{0}; std::mutex batch_mutex; std::deque<ParsedBatch> ready_batches; std::deque<std::pair<std::string,std::string>> ready_images; std::unordered_map<std::string,std::string> remote_files; std::atomic<bool> loading{false}; std::string load_error;
 bool color(XftColor&c,const char*h){return XftColorAllocName(d,DefaultVisual(d,screen),DefaultColormap(d,screen),h,&c);}
 void init(){
  d=XOpenDisplay(nullptr);if(!d){std::fprintf(stderr,"x11md: cannot open X display\n");std::exit(1);}
  std::signal(SIGCHLD,SIG_IGN);screen=DefaultScreen(d);int sw=DisplayWidth(d,screen),sh=DisplayHeight(d,screen);
  // Start at 4:3, fitted to the available screen area. This is initial geometry only.
  const int safeW=std::max(1,sw-32);
  const int safeH=std::max(1,sh-80);
  const double scale=std::min({1.0,(double)safeW/START_W,(double)safeH/START_H});
  width=std::max(1,(int)std::lround(START_W*scale));
  height=std::max(1,(int)std::lround(START_H*scale));
  int x=std::max(0,(sw-width)/2),y=std::max(0,(sh-height)/2);
  win=XCreateSimpleWindow(d,RootWindow(d,screen),x,y,width,height,0,BlackPixel(d,screen),BlackPixel(d,screen));
  XStoreName(d,win,"X11MD");
  XSelectInput(d,win,ExposureMask|KeyPressMask|ButtonPressMask|ButtonReleaseMask|PointerMotionMask|StructureNotifyMask);
  wm_delete=XInternAtom(d,"WM_DELETE_WINDOW",False);XSetWMProtocols(d,win,&wm_delete,1);
  XSizeHints hints{};hints.flags=PMinSize|PPosition;hints.x=x;hints.y=y;
  // 4:3 is only the initial geometry, not a resize constraint.
  hints.min_width=std::min(width,270);hints.min_height=std::min(height,240);
  XSetWMNormalHints(d,win,&hints);
  Atom pid=XInternAtom(d,"_NET_WM_PID",False);unsigned long p=(unsigned long)getpid();XChangeProperty(d,win,pid,XA_CARDINAL,32,PropModeReplace,(unsigned char*)&p,1);
  gc=XCreateGC(d,win,0,nullptr);
  color(fg,FG);color(muted,MUTED);color(white,"#ffffff");color(red,"#ff7373");color(green,"#a6e3a1");color(blue,"#89b4fa");color(yellow,"#f9e2af");color(cyan,"#89dceb");color(purple,"#cba6f7");color(selection,"#343434");
  open_fonts();
  if(!font||!bold||!italic||!codefont){std::fprintf(stderr,"x11md: font initialization failed\n");std::exit(1);}
  ensure_backbuffer();
  utf8=XInternAtom(d,"UTF8_STRING",False);clipboard=XInternAtom(d,"CLIPBOARD",False);targets=XInternAtom(d,"TARGETS",False);text_atom=XInternAtom(d,"TEXT",False);primary=XA_PRIMARY;
  XMapWindow(d,win);XFlush(d);
 }
 XftFont* heading_font(int level){return heading_fonts[(size_t)std::clamp(level,1,6)-1]?heading_fonts[(size_t)std::clamp(level,1,6)-1]:bold;}
 void open_fonts(){
  char spec[96];std::snprintf(spec,sizeof(spec),"sans:size=%d",FONT_SIZE);font=XftFontOpenName(d,screen,spec);
  std::snprintf(spec,sizeof(spec),"sans:style=Bold:size=%d",FONT_SIZE);bold=XftFontOpenName(d,screen,spec);
  std::snprintf(spec,sizeof(spec),"sans:style=Italic:size=%d",FONT_SIZE);italic=XftFontOpenName(d,screen,spec);
  std::snprintf(spec,sizeof(spec),"monospace:size=%d",CODE_SIZE);codefont=XftFontOpenName(d,screen,spec);
  for(int i=0;i<6;++i){int sz=std::max(10,(int)std::lround((32-i*3)*ZOOM_PERCENT/100.0));std::snprintf(spec,sizeof(spec),"sans:style=Bold:size=%d",sz);heading_fonts[(size_t)i]=XftFontOpenName(d,screen,spec);}
 }
 void zoom(int delta){int next=std::clamp(ZOOM_PERCENT+delta,60,240);if(next==ZOOM_PERCENT)return;ZOOM_PERCENT=next;FONT_SIZE=std::max(9,16*ZOOM_PERCENT/100);CODE_SIZE=std::max(8,14*ZOOM_PERCENT/100);if(font)XftFontClose(d,font);if(bold)XftFontClose(d,bold);if(italic)XftFontClose(d,italic);if(codefont)XftFontClose(d,codefont);for(auto*&f:heading_fonts)if(f){XftFontClose(d,f);f=nullptr;}open_fonts();sel_a=sel_b=-1;layout();}
 void ensure_backbuffer(){
  if(!d||!win||width<=0||height<=0)return;
  if(back&&back_w==width&&back_h==height)return;
  if(draw){XftDrawDestroy(draw);draw=nullptr;}
  if(back){XFreePixmap(d,back);back=0;}
  back=XCreatePixmap(d,win,(unsigned)width,(unsigned)height,(unsigned)DefaultDepth(d,screen));
  if(!back){std::fprintf(stderr,"x11md: cannot allocate backbuffer\n");std::exit(1);}
  back_w=width;back_h=height;
  draw=XftDrawCreate(d,back,DefaultVisual(d,screen),DefaultColormap(d,screen));
  if(!draw){std::fprintf(stderr,"x11md: cannot create backbuffer text surface\n");std::exit(1);}
 }
 void clamp_window(){
  if(!d||!win)return;
  const int sw=DisplayWidth(d,screen),sh=DisplayHeight(d,screen);
  Window root=None,parent=None,*children=nullptr;unsigned count=0;
  if(!XQueryTree(d,win,&root,&parent,&children,&count))return;
  if(children)XFree(children);
  // A reparenting WM places the client inside a frame. Move that frame,
  // otherwise clamping the client itself only changes its position inside it.
  Window mover=(parent!=None&&parent!=root)?parent:win;
  XWindowAttributes a{};if(!XGetWindowAttributes(d,mover,&a))return;
  Window child=None;int rx=0,ry=0;
  if(!XTranslateCoordinates(d,mover,root,0,0,&rx,&ry,&child))return;
  const int outer_w=a.width+2*a.border_width,outer_h=a.height+2*a.border_width;
  const int nx=std::clamp(rx,0,std::max(0,sw-outer_w));
  const int ny=std::clamp(ry,0,std::max(0,sh-outer_h));
  if(nx!=rx||ny!=ry)XMoveWindow(d,mover,nx,ny);
 }

 int tw(XftFont*f,std::string_view s){XGlyphInfo e{};XftTextExtentsUtf8(d,f,(FcChar8*)s.data(),(int)s.size(),&e);return e.xOff;}
 std::vector<std::string> wrap(std::string_view s,XftFont*f,int maxw){
  std::vector<std::string>out;std::string cur,word;
  auto flush=[&]{if(word.empty())return;std::string candidate=cur.empty()?word:cur+" "+word;if(!cur.empty()&&tw(f,candidate)>maxw){out.push_back(cur);cur=word;}else cur=std::move(candidate);word.clear();};
  for(size_t i=0;i<s.size();){
   if(s[i]=='<'&&i+4<=s.size()){
    std::string tag;size_t z=s.find('>',i+1);if(z!=std::string_view::npos&&z-i<=7){tag=std::string(s.substr(i,z-i+1));std::transform(tag.begin(),tag.end(),tag.begin(),[](unsigned char c){return (char)std::tolower(c);});if(tag=="<br>"||tag=="<br/>"||tag=="<br />"){flush();if(!cur.empty()){out.push_back(cur);cur.clear();}i=z+1;continue;}}
   }
   // Keep image and link syntax intact even when their labels/titles contain spaces.
   if(s[i]=='!'&&i+1<s.size()&&s[i+1]=='['){std::string alt,url,title;size_t end=0;if(parse_inline_image_at(s,i,alt,url,title,end)){flush();if(!cur.empty()){out.push_back(cur);cur.clear();}out.emplace_back(s.substr(i,end-i));i=end;continue;}}
   if(s[i]=='['){size_t rb=s.find("](",i+1);if(rb!=std::string_view::npos){size_t z=rb+2;int depth=0;char quote=0;for(;z<s.size();++z){char c=s[z];if(quote){if(c==quote&&(z==0||s[z-1]!='\\'))quote=0;continue;}if(c=='\''||c=='\"'){quote=c;continue;}if(c=='(')++depth;else if(c==')'){if(depth==0)break;--depth;}}if(z<s.size()){word.append(s.substr(i,z-i+1));i=z+1;continue;}}}
   char c=s[i++];if(c=='\n'){flush();out.push_back(cur);cur.clear();}else if(std::isspace((unsigned char)c))flush();else word+=c;
  }
  flush();if(!cur.empty()||out.empty())out.push_back(cur);return out;
 }
 void tokenize_code(const std::string&s,std::vector<Span>&sp){
  static const std::vector<std::string>kw={"alignas","alignof","and","asm","auto","bool","break","case","catch","char","class","concept","const","constexpr","continue","co_await","co_return","co_yield","decltype","default","delete","do","double","else","enum","explicit","export","extern","false","float","for","friend","if","inline","int","long","namespace","new","noexcept","nullptr","operator","private","protected","public","register","reinterpret_cast","return","short","signed","sizeof","static","static_assert","struct","switch","template","this","thread_local","throw","true","try","typedef","typename","union","unsigned","using","virtual","void","volatile","while","include","define","import","from","def","async","await","function","let","var","const","class","try","except","finally","lambda","pass","yield","package","func","var","go","fn","pub","mut","impl","use","mod","match"};
  size_t i=0;while(i<s.size()){size_t j=i;XftColor*c=&fg;unsigned char ch=s[i];
   if((ch=='/'&&i+1<s.size()&&s[i+1]=='/')||(ch=='/'&&i+1<s.size()&&s[i+1]=='*')){bool multi=s[i+1]=='*';j=i+(multi?2:2);if(multi){while(j+1<s.size()&&!(s[j]=='*'&&s[j+1]=='/'))++j;if(j+1<s.size())j+=2;}else j=s.size();c=&muted;}
   else if(ch=='#'&&(i==0||std::isspace((unsigned char)s[i-1]))){j=s.size();c=&purple;}
   else if(ch=='"'||ch=='\''||ch=='`'){char q=(char)ch;j=i+1;while(j<s.size()){if(s[j]=='\\'&&j+1<s.size()){j+=2;continue;}if(s[j++]==q)break;}c=&green;}
   else if(std::isdigit(ch)){j=i+1;while(j<s.size()&&(std::isalnum((unsigned char)s[j])||s[j]=='.'||s[j]=='_'||s[j]=='x'||s[j]=='X'))++j;c=&yellow;}
   else if(std::isalpha(ch)||ch=='_'){j=i+1;while(j<s.size()&&(std::isalnum((unsigned char)s[j])||s[j]=='_'))++j;std::string w=s.substr(i,j-i);if(std::find(kw.begin(),kw.end(),w)!=kw.end())c=&blue;else if(j<s.size()&&s[j]=='(')c=&cyan;}
   else{j=i+1;}
   Span a;a.text=s.substr(i,j-i);a.color=c;a.font=codefont;a.start=i;sp.push_back(std::move(a));i=j;
  }
 }
 Image*load_inline_image(const std::string&source){
  if(source.empty()||starts(source,"data:"))return nullptr;
  if(starts(source,"http://")||starts(source,"https://"))return load_image(source);
  std::filesystem::path p(source);if(p.is_relative()&&!image_base.empty())p=(image_base/p).lexically_normal();
  return load_image(p.string());
 }
 std::pair<int,int>inline_image_size(const Image&im){
  const double maxw=std::max(24.0,(double)width-2.0*MARGIN-18.0);
  const double maxh=std::max(80.0,(double)height-HEADER_H)*0.70;
  const double scale=std::min({1.0,maxw/im.w,maxh/im.h});
  return {std::max(1,(int)std::lround(im.w*scale)),std::max(1,(int)std::lround(im.h*scale))};
 }
 void tokenize_inline(VisualLine&line,bool base_bold=false,XftColor*base_color=nullptr,XftFont*base_font=nullptr){
  const std::string src=line.text;line.text.clear();line.spans.clear();
  struct Style{bool b=false,i=false,c=false,s=false,u=false;std::string href;};
  auto emit=[&](std::string_view v,const Style&st){if(v.empty())return;Span a;a.text=std::string(v);a.start=(int)line.text.size();a.href=st.href;a.font=st.c?codefont:(st.i?italic:(st.b?(base_font?base_font:bold):(base_font?base_font:font)));a.color=st.href.empty()?(st.c?&yellow:(base_color?base_color:&fg)):&cyan;a.underline=st.u||!st.href.empty();a.strike=st.s;line.text.append(v);if(!line.spans.empty()){auto&z=line.spans.back();if(!z.is_image&&!a.is_image&&z.start+(int)z.text.size()==a.start&&z.color==a.color&&z.font==a.font&&z.href==a.href&&z.underline==a.underline&&z.strike==a.strike){z.text+=a.text;return;}}line.spans.push_back(std::move(a));};
  auto emit_image=[&](std::string_view alt,std::string_view url,const Style&st){
   Image*im=load_inline_image(std::string(url));
   if(!im){emit(alt.empty()?std::string_view("[image unavailable]"):alt,st);return;}
   auto [iw,ih]=inline_image_size(*im);Span a;a.text=std::string(alt);a.start=(int)line.text.size();a.is_image=true;a.image_ptr=im;a.image_w=iw;a.image_h=ih;a.href=st.href;
   line.text+=a.text;line.spans.push_back(std::move(a));line.height=std::max(line.height,ih);
  };
  auto entity=[&](std::string_view e)->std::string{if(e=="amp")return "&";if(e=="lt")return "<";if(e=="gt")return ">";if(e=="quot")return "\"";if(e=="apos"||e=="#39")return "'";if(e=="nbsp")return " ";if(e=="copy")return "©";if(e=="reg")return "®";if(e=="trade")return "™";if(e=="hellip")return "…";if(e=="mdash")return "—";if(e=="ndash")return "–";if(e.size()>1&&e[0]=='#'){try{unsigned long cp=std::stoul(std::string(e.substr(e[1]=='x'||e[1]=='X'?2:1)),nullptr,(e[1]=='x'||e[1]=='X')?16:10);if(cp<=0x10ffff){std::string o;if(cp<0x80)o+=(char)cp;else if(cp<0x800){o+=(char)(0xc0|(cp>>6));o+=(char)(0x80|(cp&63));}else if(cp<0x10000){o+=(char)(0xe0|(cp>>12));o+=(char)(0x80|((cp>>6)&63));o+=(char)(0x80|(cp&63));}else{o+=(char)(0xf0|(cp>>18));o+=(char)(0x80|((cp>>12)&63));o+=(char)(0x80|((cp>>6)&63));o+=(char)(0x80|(cp&63));}return o;}}catch(...){}}return "&"+std::string(e)+";";};
  std::function<void(std::string_view,Style,int)> parse=[&](std::string_view v,Style st,int depth){if(depth>12){emit(v,st);return;}size_t i=0;while(i<v.size()){
   if(v[i]=='\\'&&i+1<v.size()&&std::ispunct((unsigned char)v[i+1])){emit(v.substr(i+1,1),st);i+=2;continue;}
   if(v[i]=='&'){size_t z=v.find(';',i+1);if(z!=std::string_view::npos&&z-i<=12){std::string e=entity(v.substr(i+1,z-i-1));emit(e,st);i=z+1;continue;}}
   if(v[i]=='`'){size_t n=1;while(i+n<v.size()&&v[i+n]=='`')++n;std::string mark(n,'`');size_t z=v.find(mark,i+n);if(z!=std::string_view::npos){Style q=st;q.c=true;q.b=q.i=q.s=q.u=false;std::string code(v.substr(i+n,z-i-n));if(code.size()>=2&&code.front()==' '&&code.back()==' '&&code.find_first_not_of(' ' )!=std::string::npos){code=code.substr(1,code.size()-2);}emit(code,q);i=z+n;continue;}}
   if(v[i]=='!'&&i+1<v.size()&&v[i+1]=='['){
    std::string alt,url,title;size_t end=0;
    if(parse_inline_image_at(v,i,alt,url,title,end)){emit_image(alt,url,st);i=end;continue;}
    size_t rb=v.find(']',i+2);if(rb!=std::string_view::npos){std::string label(v.substr(i+2,rb-i-2)),id=label;size_t finish=rb+1;if(finish<v.size()&&v[finish]=='['){size_t rz=v.find(']',finish+1);if(rz!=std::string_view::npos){if(rz>finish+1)id=std::string(v.substr(finish+1,rz-finish-1));finish=rz+1;}}auto ri=references.find(normalize_ref(id));if(ri!=references.end()){emit_image(label,ri->second,st);i=finish;continue;}}
   }
   if(v[i]=='['){size_t rb=v.find(']',i+1);if(rb!=std::string_view::npos){if(rb+1<v.size()&&v[rb+1]=='('){size_t z=v.find(')',rb+2);if(z!=std::string_view::npos){std::string dest=trim(std::string(v.substr(rb+2,z-rb-2)));size_t spc=dest.find_first_of(" \t");if(spc!=std::string::npos)dest.resize(spc);Style q=st;q.href=dest;parse(v.substr(i+1,rb-i-1),q,depth+1);i=z+1;continue;}}else{std::string label(v.substr(i+1,rb-i-1)),ref=normalize_ref(label);size_t end=rb+1;std::string id=label;if(end<v.size()&&v[end]=='['){size_t rz=v.find(']',end+1);if(rz!=std::string_view::npos){if(rz>end+1)id=std::string(v.substr(end+1,rz-end-1));end=rz+1;}}auto ri=references.find(normalize_ref(id));if(ri!=references.end()){Style q=st;q.href=ri->second;parse(v.substr(i+1,rb-i-1),q,depth+1);i=end;continue;}}}}
   if(v[i]=='<' ){size_t z=v.find('>',i+1);if(z!=std::string_view::npos){std::string tag=trim(std::string(v.substr(i+1,z-i-1)));std::string low=tag;std::transform(low.begin(),low.end(),low.begin(),[](unsigned char c){return (char)std::tolower(c);});if(starts(low,"http://")||starts(low,"https://")||starts(low,"mailto:")){Style q=st;q.href=tag;emit(v.substr(i+1,z-i-1),q);i=z+1;continue;}if(low=="br"||low=="br/"||low=="br /"){emit(" ",st);i=z+1;continue;}if(!low.empty()&&low[0]!='/'){std::string name=low.substr(0,low.find_first_of(" />"));std::string close="</"+name+">";size_t cz=v.find(close,z+1);if(cz!=std::string_view::npos){Style q=st;if(name=="b"||name=="strong"||name=="h1"||name=="h2"||name=="h3"||name=="h4"||name=="h5"||name=="h6")q.b=true;else if(name=="i"||name=="em")q.i=true;else if(name=="u"||name=="ins")q.u=true;else if(name=="s"||name=="del"||name=="strike")q.s=true;else if(name=="code"||name=="kbd"||name=="samp")q.c=true;else if(name=="mark")q.b=true;else if(name=="a"){q.href.clear();size_t h=low.find("href=");if(h!=std::string::npos){h+=5;char quote=(h<low.size()&&(low[h]=='\''||low[h]=='\"'))?low[h++]:0;size_t he=quote?low.find(quote,h):low.find_first_of(" >",h);q.href=tag.substr(h,he==std::string::npos?std::string::npos:he-h);}}else if(name=="p"||name=="div"||name=="span"||name=="section"||name=="article"||name=="header"||name=="footer"||name=="main"||name=="small"||name=="sub"||name=="sup"||name=="blockquote"||name=="ul"||name=="ol"||name=="li"){if(name=="blockquote")q.i=true;}else{emit(v.substr(i,z-i+1),st);i=z+1;continue;}parse(v.substr(z+1,cz-z-1),q,depth+1);i=cz+close.size();continue;}}}}
   const char*marks[]={"***","___","**","__","~~","*","_"};bool matched=false;for(const char*m:marks){size_t ml=std::strlen(m);if(i+ml>v.size()||v.substr(i,ml)!=m)continue;if((m[0]=='_'&&i>0&&std::isalnum((unsigned char)v[i-1]))||(m[0]=='_'&&i+ml<v.size()&&std::isalnum((unsigned char)v[i+ml])))continue;size_t z=v.find(m,i+ml);if(z==std::string_view::npos||z==i+ml)continue;Style q=st;if(ml==3){q.b=true;q.i=true;}else if(m[0]=='~')q.s=true;else if(ml==2)q.b=true;else q.i=true;parse(v.substr(i+ml,z-i-ml),q,depth+1);i=z+ml;matched=true;break;}if(matched)continue;
   size_t z=i+1;while(z<v.size()&&v[z]!='\\'&&v[z]!='&'&&v[z]!='`'&&v[z]!='['&&v[z]!='<'&&v[z]!='*'&&v[z]!='_'&&v[z]!='~'&&v[z]!='!')++z;emit(v.substr(i,z-i),st);i=z;
  }};
  Style base;base.b=base_bold;parse(src,base,0);
 }
 void wake_loader(){if(wake_pipe[1]>=0){unsigned char b=1;(void)write(wake_pipe[1],&b,1);}}
 void start_loader(const std::string&path,const std::string&fallback){
  source_path=path;source_fallback=fallback;
  if(wake_pipe[0]<0 && pipe(wake_pipe)!=0){std::fprintf(stderr,"x11md: pipe failed: %s\n",std::strerror(errno));std::exit(1);}
  fcntl(wake_pipe[0],F_SETFL,fcntl(wake_pipe[0],F_GETFL,0)|O_NONBLOCK);
  fcntl(wake_pipe[1],F_SETFL,fcntl(wake_pipe[1],F_GETFL,0)|O_NONBLOCK);
  loading=true;
  const uint64_t generation=++load_generation;
  loader=std::thread([this,path,fallback,generation]{
   std::string source;
   if(!path.empty()){
    std::ifstream f(path,std::ios::binary);
    if(!f){if(generation==load_generation.load()){std::lock_guard<std::mutex>g(batch_mutex);load_error="Cannot open: "+path;loading=false;wake_loader();}return;}
    source.assign(std::istreambuf_iterator<char>(f),{});
   }else source=fallback;
   std::unordered_map<std::string,std::string> refs;
   auto parsed=parse_markdown(source,&refs);
   if(generation!=load_generation.load())return;
   std::vector<std::string> remote_urls;std::unordered_map<std::string,bool> seen;
   auto remember_remote=[&](const std::string&url){if((starts(url,"http://")||starts(url,"https://"))&&!seen.contains(url)){seen.emplace(url,true);remote_urls.push_back(url);}};
   for(const auto &b:parsed){
    if(b.kind==Kind::Image)remember_remote(b.url);
    auto scan_inline=[&](const std::string&text){
     for(size_t pos=0;pos<text.size();++pos)if(text[pos]=='!'){
      std::string alt,url,title;size_t end=0;
      if(parse_inline_image_at(text,pos,alt,url,title,end)){remember_remote(url);pos=end?end-1:pos;}
     }
    };
    scan_inline(b.text);for(const auto&row:b.cells)for(const auto&cell:row)scan_inline(cell);
   }
   for(const auto&entry:refs)remember_remote(entry.second);
   constexpr size_t batch_size=8;
   bool first=true;
   for(size_t i=0;i<parsed.size();i+=batch_size){
    if(generation!=load_generation.load())return;
    ParsedBatch batch;size_t end=std::min(parsed.size(),i+batch_size);
    batch.blocks.insert(batch.blocks.end(),std::make_move_iterator(parsed.begin()+i),std::make_move_iterator(parsed.begin()+end));
    if(first){batch.refs=std::move(refs);batch.has_refs=true;first=false;}
    {std::lock_guard<std::mutex>g(batch_mutex);ready_batches.push_back(std::move(batch));}
    wake_loader();
   }
   if(generation!=load_generation.load())return;
   if(first){ParsedBatch batch;batch.refs=std::move(refs);batch.has_refs=true;{std::lock_guard<std::mutex>g(batch_mutex);ready_batches.push_back(std::move(batch));}wake_loader();}
   // Fetch remote images off the X11 thread. Decoding and XImage creation stay on the main thread.
   for(const auto &url:remote_urls){
    if(generation!=load_generation.load())return;
    std::string temp=download_image_temp(url);
    if(!temp.empty()){if(generation!=load_generation.load()){unlink(temp.c_str());return;}{std::lock_guard<std::mutex>g(batch_mutex);ready_images.emplace_back(url,std::move(temp));}wake_loader();}
   }
   if(generation==load_generation.load()){loading=false;wake_loader();}
  });
 }
 void reload_document(){
  ++load_generation;
  if(loader.joinable())retired_loaders.emplace_back(std::move(loader));
  {std::lock_guard<std::mutex>g(batch_mutex);ready_batches.clear();ready_images.clear();load_error.clear();}
  for(auto &entry:remote_files)if(!entry.second.empty())unlink(entry.second.c_str());
  remote_files.clear();blocks.clear();lines.clear();references.clear();matches.clear();
  scroll=0;content_h=0;match_index=-1;sel_a=sel_b=-1;sel_char_a=sel_char_b=-1;
  search_active=false;query.clear();
  start_loader(source_path,source_fallback);
  render();
 }
 void drain_loader(){
  if(wake_pipe[0]>=0){unsigned char buf[256];while(read(wake_pipe[0],buf,sizeof(buf))>0){}}
  bool changed=false;
  {std::lock_guard<std::mutex>g(batch_mutex);
   while(!ready_batches.empty()){
    ParsedBatch batch=std::move(ready_batches.front());ready_batches.pop_front();
    if(batch.has_refs)references=std::move(batch.refs);
    for(auto &b:batch.blocks){
     if(b.kind==Kind::Image&&!image_base.empty()&&!starts(b.url,"http://")&&!starts(b.url,"https://")&&b.url.find("://")==std::string::npos&&!starts(b.url,"data:")){std::filesystem::path ip(b.url);if(ip.is_relative())b.url=(image_base/ip).lexically_normal().string();}
     blocks.push_back(std::move(b));
    }
    changed=true;
   }
   while(!ready_images.empty()){auto item=std::move(ready_images.front());ready_images.pop_front();remote_files[item.first]=std::move(item.second);changed=true;}
   if(!load_error.empty()){blocks.clear();Block b(Kind::Paragraph);b.text=load_error;blocks.push_back(std::move(b));load_error.clear();changed=true;}
  }
  if(changed)layout();
 }
 void layout(){
  lines.clear();int y=HEADER_H+MARGIN;int avail=std::max(80,width-2*MARGIN-12);
  for(size_t bi=0;bi<blocks.size();++bi){auto&b=blocks[bi];
   if(b.kind==Kind::Rule){y+=12;VisualLine l;l.y=y;l.block=(int)bi;lines.push_back(std::move(l));y+=20;continue;}
   if(b.kind==Kind::Table){
    int cols=1;for(const auto&row:b.cells)cols=std::max(cols,(int)row.size());
    const int cw=std::max(32,avail/std::max(1,cols));std::vector<int>widths((size_t)cols,cw);widths.back()=std::max(32,avail-cw*(cols-1));
    for(size_t ri=0;ri<b.cells.size();++ri){
     std::vector<std::vector<std::string>>wrapped((size_t)cols);int rowLines=1;
     for(int c=0;c<cols;++c){std::string cell=c<(int)b.cells[ri].size()?b.cells[ri][(size_t)c]:"";wrapped[(size_t)c]=wrap(cell,font,std::max(20,widths[(size_t)c]-14));rowLines=std::max(rowLines,(int)wrapped[(size_t)c].size());}
     for(int rr=0;rr<rowLines;++rr){
      VisualLine l;l.y=y;l.block=(int)bi;l.table_row=true;l.table_header=(ri==0);l.table_widths=widths;l.table_alignments=b.alignments;
      for(int c=0;c<cols;++c){
       std::string cell=rr<(int)wrapped[(size_t)c].size()?wrapped[(size_t)c][(size_t)rr]:"";
       VisualLine cell_line;cell_line.text=cell;cell_line.block=(int)bi;tokenize_inline(cell_line,ri==0);cell=cell_line.text;
       l.table_cells.push_back(cell);l.table_spans.push_back(std::move(cell_line.spans));l.height=std::max(l.height,cell_line.height);
       if(c)l.text+=" | ";
       l.text+=cell;
      }
      lines.push_back(std::move(l));y+=std::max(FONT_SIZE,lines.back().height)+LINE_GAP;
     }
     y+=2;
    }
    y+=BLOCK_GAP;continue;
   }
   if(b.kind==Kind::Image){Image*im=load_image(b.url);int iw=0,ih=0;if(im){double mw=avail,mh=std::max(120.0,(height-HEADER_H)*0.70);double sx=b.image_width>0?(double)b.image_width/im->w:1.0;double sy=b.image_height>0?(double)b.image_height/im->h:1.0;double scale=(b.image_width>0||b.image_height>0)?std::min(sx,sy):1.0;if(b.image_width<=0&&b.image_height>0)scale=sy;if(b.image_height<=0&&b.image_width>0)scale=sx;scale=std::min({scale,mw/im->w,mh/im->h});iw=std::max(1,(int)std::lround(im->w*scale));ih=std::max(1,(int)std::lround(im->h*scale));}VisualLine l;l.text=b.alt.empty()?"[image unavailable]":b.alt;l.y=y;l.block=(int)bi;l.image=true;l.image_w=iw;l.image_h=ih;l.height=ih?ih:FONT_SIZE+LINE_GAP;lines.push_back(std::move(l));y+=lines.back().height+IMAGE_BLOCK_GAP;continue;}
   bool code=b.kind==Kind::Code;XftFont*hf=heading_font(b.level);XftFont*f=code?codefont:(b.kind==Kind::Heading?hf:font);int fs=code?CODE_SIZE:(b.kind==Kind::Heading?hf->ascent+hf->descent:FONT_SIZE);int indent=b.kind==Kind::Quote?14:b.kind==Kind::List?18+b.indent:0;int maxw=std::max(60,avail-indent-(code?42:0));std::vector<std::string>wrapped;
   if(code){size_t cp=0;while(cp<=b.text.size()){size_t ce=b.text.find('\n',cp);if(ce==std::string::npos)ce=b.text.size();wrapped.emplace_back(b.text.substr(cp,ce-cp));if(ce==b.text.size())break;cp=ce+1;}}
   else wrapped=wrap(b.text,f,maxw);
   int cl=0;for(auto&txt:wrapped){std::string shown=txt;int marker_len=0;if(b.kind==Kind::List){std::string marker=b.ordered?std::to_string(b.list_number++)+".  ":"•  ";if(b.task)marker+=b.task_done?"[x] ":"[ ] ";marker_len=(int)marker.size();shown=marker+shown;}if(b.kind==Kind::Quote)shown=">  "+shown;VisualLine l;l.text=shown;l.selectable_start=marker_len;l.y=y;l.block=(int)bi;l.code=code;l.code_line=code?++cl:0;if(code)tokenize_code(l.text,l.spans);else tokenize_inline(l,b.kind==Kind::Heading,b.kind==Kind::Quote?&muted:nullptr,b.kind==Kind::Heading?hf:nullptr);int line_h=std::max(fs,l.height);lines.push_back(std::move(l));y+=line_h+LINE_GAP;}
   y+=BLOCK_GAP;
  }
  content_h=y+MARGIN;scroll=std::clamp(scroll,0,std::max(0,content_h-(height-HEADER_H)));
  rebuild_matches();
 }
 Image*load_image(const std::string&path){
  auto found=images.find(path);if(found!=images.end())return &found->second;
  if(starts(path,"http://")||starts(path,"https://")){
   auto ready=remote_files.find(path);if(ready==remote_files.end())return nullptr;
   std::string temp=ready->second;Image *decoded=load_image(temp);
   if(!decoded){images.erase(temp);unlink(temp.c_str());remote_files.erase(ready);return nullptr;}
   Image remote;remote.w=decoded->w;remote.h=decoded->h;remote.rgba=std::move(decoded->rgba);
   images.erase(temp);unlink(temp.c_str());remote_files.erase(ready);
   auto [it,inserted]=images.emplace(path,std::move(remote));(void)inserted;return &it->second;
  }
  // One decoding pipeline for every supported still/animated image format.
  // FFmpeg chooses the demuxer and decoder from file contents, not extension.
  std::vector<unsigned char> rgba;int iw=0,ih=0;
  AVFormatContext *format=nullptr;
  AVCodecContext *codec=nullptr;
  AVPacket *packet=nullptr;
  AVFrame *frame=nullptr;
  SwsContext *scale=nullptr;
  auto cleanup=[&](){
   if(scale)sws_freeContext(scale);
   if(frame)av_frame_free(&frame);
   if(packet)av_packet_free(&packet);
   if(codec)avcodec_free_context(&codec);
   if(format)avformat_close_input(&format);
  };
  int rc=avformat_open_input(&format,path.c_str(),nullptr,nullptr);
  if(rc>=0)rc=avformat_find_stream_info(format,nullptr);
  int stream_index=-1;
  if(rc>=0){
   const AVCodec *decoder=nullptr;
   stream_index=av_find_best_stream(format,AVMEDIA_TYPE_VIDEO,-1,-1,&decoder,0);
   if(stream_index>=0&&decoder){
    codec=avcodec_alloc_context3(decoder);
    if(codec&&avcodec_parameters_to_context(codec,format->streams[stream_index]->codecpar)>=0){
     codec->max_pixels=60000000;
     if(avcodec_open2(codec,decoder,nullptr)<0){avcodec_free_context(&codec);}
    }else if(codec)avcodec_free_context(&codec);
   }
  }
  if(codec){
   packet=av_packet_alloc();frame=av_frame_alloc();
   auto convert_frame=[&]()->bool{
    if(!frame||frame->width<=0||frame->height<=0||frame->width>16384||frame->height>16384||
       (uint64_t)frame->width*(uint64_t)frame->height>60000000ULL)return false;
    const int w=frame->width,h=frame->height;
    SwsContext *next=sws_getCachedContext(scale,w,h,(AVPixelFormat)frame->format,w,h,AV_PIX_FMT_RGBA,SWS_BILINEAR,nullptr,nullptr,nullptr);
    if(!next)return false;scale=next;
    rgba.resize((size_t)w*(size_t)h*4);
    uint8_t *dst[4]={rgba.data(),nullptr,nullptr,nullptr};int stride[4]={w*4,0,0,0};
    if(sws_scale(scale,frame->data,frame->linesize,0,h,dst,stride)<=0){rgba.clear();return false;}
    iw=w;ih=h;return true;
   };
   if(packet&&frame){
    while(av_read_frame(format,packet)>=0){
     if(packet->stream_index==stream_index){
      if(avcodec_send_packet(codec,packet)>=0){
       while(avcodec_receive_frame(codec,frame)>=0){if(convert_frame())break;}
      }
     }
     av_packet_unref(packet);
     if(!rgba.empty())break;
    }
    if(rgba.empty()&&avcodec_send_packet(codec,nullptr)>=0){
     while(avcodec_receive_frame(codec,frame)>=0){if(convert_frame())break;}
    }
   }
  }
  cleanup();
  if(rgba.empty()||iw<=0||ih<=0)return nullptr;
  Image im;im.w=iw;im.h=ih;im.rgba=std::move(rgba);auto [it,ok]=images.emplace(path,std::move(im));(void)ok;return &it->second;
 }
 XImage*scaled_image(Image&im,int w,int h){
  if(w<=0||h<=0)return nullptr;
  uint64_t key=((uint64_t)(uint32_t)w<<32)|(uint32_t)h;auto it=im.scaled.find(key);if(it!=im.scaled.end())return it->second;
  if(im.scaled.size()>=4){auto old=im.scaled.begin();if(old->second)XDestroyImage(old->second);im.scaled.erase(old);}
  XImage*x=XCreateImage(d,DefaultVisual(d,screen),DefaultDepth(d,screen),ZPixmap,0,nullptr,w,h,32,0);if(!x)return nullptr;
  x->data=(char*)std::calloc((size_t)h,(size_t)x->bytes_per_line);if(!x->data){x->data=nullptr;XDestroyImage(x);return nullptr;}
  Visual*v=DefaultVisual(d,screen);auto pack=[](unsigned c,unsigned long mask){if(!mask)return 0UL;int shift=0;while(shift<(int)(sizeof(mask)*8)&&((mask>>shift)&1UL)==0)++shift;unsigned long max=mask>>shift;return (((unsigned long)c*max/255UL)<<shift)&mask;};
  auto channel=[&](int sx,int sy,int c){sx=std::clamp(sx,0,im.w-1);sy=std::clamp(sy,0,im.h-1);return (double)im.rgba[((size_t)sy*im.w+(size_t)sx)*4+(size_t)c];};
  const int bytes=(x->bits_per_pixel+7)/8;
  auto store_pixel=[&](int xx,int yy,unsigned long px){unsigned char*dst=(unsigned char*)x->data+(size_t)yy*x->bytes_per_line+(size_t)xx*bytes;if(x->byte_order==LSBFirst){for(int k=0;k<bytes;++k)dst[k]=(unsigned char)(px>>(k*8));}else{for(int k=0;k<bytes;++k)dst[k]=(unsigned char)(px>>((bytes-1-k)*8));}};
  for(int yy=0;yy<h;++yy){double fy=((yy+0.5)*im.h/h)-0.5;int y0=(int)std::floor(fy);double wy=fy-y0;for(int xx=0;xx<w;++xx){double fx=((xx+0.5)*im.w/w)-0.5;int x0=(int)std::floor(fx);double wx=fx-x0;double vals[4]{};for(int c=0;c<4;++c){double a=channel(x0,y0,c),b=channel(x0+1,y0,c),cc=channel(x0,y0+1,c),dd=channel(x0+1,y0+1,c);vals[c]=(a*(1-wx)+b*wx)*(1-wy)+(cc*(1-wx)+dd*wx)*wy;}unsigned a=(unsigned)std::clamp(vals[3],0.0,255.0);unsigned r=(unsigned)std::clamp(vals[0],0.0,255.0)*a/255,g=(unsigned)std::clamp(vals[1],0.0,255.0)*a/255,b=(unsigned)std::clamp(vals[2],0.0,255.0)*a/255;unsigned long px=pack(r,v->red_mask)|pack(g,v->green_mask)|pack(b,v->blue_mask);store_pixel(xx,yy,px);}}
  im.scaled.emplace(key,x);return x;
 }
 ~App(){for(auto&[path,im]:images){(void)path;for(auto&[key,x]:im.scaled){(void)key;if(x)XDestroyImage(x);}}if(draw)XftDrawDestroy(draw);if(back)XFreePixmap(d,back);if(font)XftFontClose(d,font);if(bold)XftFontClose(d,bold);if(italic)XftFontClose(d,italic);if(codefont)XftFontClose(d,codefont);for(auto*f:heading_fonts)if(f)XftFontClose(d,f);if(gc&&d)XFreeGC(d,gc);if(d)XCloseDisplay(d);}
 void drawstr(XftFont*f,XftColor&c,std::string_view s,int x,int y){if(!s.empty())XftDrawStringUtf8(draw,&c,f,x,y,(FcChar8*)s.data(),(int)s.size());}
 void rebuild_matches(bool jump_to_first=false){
  const int previous=match_index;
  matches.clear();match_index=-1;if(query.empty())return;
  auto lower=[](unsigned char c){return (char)std::tolower(c);};std::string needle=query;if(case_insensitive)std::transform(needle.begin(),needle.end(),needle.begin(),lower);
  for(size_t li=0;li<lines.size();++li){const std::string&src=lines[li].text;std::string hay=src;if(case_insensitive)std::transform(hay.begin(),hay.end(),hay.begin(),lower);size_t at=0;while((at=hay.find(needle,at))!=std::string::npos){matches.push_back({(int)li,(int)at,(int)needle.size()});at+=std::max<size_t>(1,needle.size());}}
  if(jump_to_first&&!matches.empty()){match_index=0;const Match&m=matches.front();scroll=std::clamp(lines[(size_t)m.line].y-HEADER_H-18,0,std::max(0,content_h-(height-HEADER_H)));}
  else if(previous>=0&&!matches.empty())match_index=std::min(previous,(int)matches.size()-1);
 }
 void jump_match(int direction){if(matches.empty())return;if(match_index<0)match_index=direction>0?0:(int)matches.size()-1;else match_index=(match_index+direction+(int)matches.size())%(int)matches.size();const Match&m=matches[(size_t)match_index];scroll=std::clamp(lines[(size_t)m.line].y-HEADER_H-18,0,std::max(0,content_h-(height-HEADER_H)));}
 void draw_spans(const VisualLine&l,int x,int baseline){if(l.spans.empty()){auto&b=blocks[l.block];XftFont*f=l.code?codefont:(b.kind==Kind::Heading?heading_font(b.level):font);XftColor&c=(b.kind==Kind::Quote)?muted:fg;drawstr(f,c,l.text,x,baseline);return;}int px=x;for(const Span&s:l.spans){if(s.is_image&&s.image_ptr){XImage*scaled=scaled_image(*s.image_ptr,s.image_w,s.image_h);if(scaled){XftFont*base=l.code?codefont:(blocks[(size_t)l.block].kind==Kind::Heading?heading_font(blocks[(size_t)l.block].level):font);XPutImage(d,back,gc,scaled,0,0,px,baseline-base->ascent,(unsigned)s.image_w,(unsigned)s.image_h);}px+=s.image_w;continue;}XftFont*f=s.font?s.font:(l.code?codefont:font);XftColor&c=s.color?*s.color:fg;int w=tw(f,s.text);drawstr(f,c,s.text,px,baseline);if(s.underline){XSetForeground(d,gc,0x89dceb);XDrawLine(d,back,gc,px,baseline+2,px+w,baseline+2);}if(s.strike){XSetForeground(d,gc,0x777777);XDrawLine(d,back,gc,px,baseline-f->ascent/3,px+w,baseline-f->ascent/3);}px+=w;}}
 int measure_prefix(const VisualLine&l,int end){end=std::clamp(end,0,(int)l.text.size());if(l.spans.empty()){XftFont*f=l.code?codefont:(blocks[(size_t)l.block].kind==Kind::Heading?heading_font(blocks[(size_t)l.block].level):font);return tw(f,std::string_view(l.text).substr(0,(size_t)end));}int w=0;for(const Span&s:l.spans){int lo=std::clamp(end-s.start,0,(int)s.text.size());if(lo>0){if(s.is_image){w+=s.image_w*lo/std::max(1,(int)s.text.size());}else w+=tw(s.font?s.font:font,std::string_view(s.text).substr(0,(size_t)lo));}if(end<=s.start)break;}return w;}
 int measure_range(const VisualLine&l,int begin,int end){return std::max(0,measure_prefix(l,end)-measure_prefix(l,begin));}
 void draw_selected_range(const VisualLine&l,int lo,int hi,int x,int baseline){
  if(l.spans.empty()){XftFont*f=l.code?codefont:(blocks[(size_t)l.block].kind==Kind::Heading?heading_font(blocks[(size_t)l.block].level):font);drawstr(f,white,std::string_view(l.text).substr((size_t)lo,(size_t)(hi-lo)),x,baseline);return;}
  int px=x;for(const Span&s:l.spans){int a=std::max(lo,s.start),b=std::min(hi,s.start+(int)s.text.size());if(b<=a)continue;int local_a=a-s.start,local_b=b-s.start;
   if(s.is_image&&s.image_ptr){XImage*scaled=scaled_image(*s.image_ptr,s.image_w,s.image_h);if(scaled&&local_b>local_a){XftFont*base=blocks[(size_t)l.block].kind==Kind::Heading?heading_font(blocks[(size_t)l.block].level):font;XPutImage(d,back,gc,scaled,0,0,px,baseline-base->ascent,(unsigned)s.image_w,(unsigned)s.image_h);}px+=s.image_w*(local_b-local_a)/std::max(1,(int)s.text.size());continue;}
   XftFont*f=s.font?s.font:font;std::string_view part(s.text.data()+local_a,(size_t)(local_b-local_a));drawstr(f,white,part,px,baseline);px+=tw(f,part);
  }
 }
 std::string link_at(const VisualLine&l,int x){
  if(l.table_row){int cx=MARGIN;for(size_t ci=0;ci<l.table_cells.size();++ci){VisualLine cell;cell.text=l.table_cells[ci];cell.block=l.block;if(ci<l.table_spans.size())cell.spans=l.table_spans[ci];int cw=ci<l.table_widths.size()?l.table_widths[ci]:80;int w=measure_prefix(cell,(int)cell.text.size());int tx=cx+7,al=ci<l.table_alignments.size()?l.table_alignments[ci]:0;if(al==1)tx=cx+(cw-w)/2;else if(al==2)tx=cx+cw-w-7;int px=tx;for(const Span&sp:cell.spans){int sw=sp.is_image?sp.image_w:tw(sp.font?sp.font:font,sp.text);if(!sp.href.empty()&&x>=px&&x<=px+sw)return sp.href;px+=sw;}cx+=cw;}return {};}
  int px=MARGIN+(l.code?42:0);for(const Span&s:l.spans){int w=s.is_image?s.image_w:tw(s.font?s.font:font,s.text);if(!s.href.empty()&&x>=px&&x<=px+w)return s.href;px+=w;}return {};
 }
 void open_link(const std::string&url){if(url.empty())return;pid_t pid=fork();if(pid==0){execlp("xdg-open","xdg-open",url.c_str(),(char*)nullptr);_exit(127);}}
 void render(){
  ensure_backbuffer();
  XSetForeground(d,gc,BlackPixel(d,screen));XFillRectangle(d,back,gc,0,0,width,height);
  // Fixed-height top chrome keeps the title and search controls out of the scrollable document.
  // Minimal chrome: no project-name banner stealing vertical space.
  if(search_active){XSetForeground(d,gc,0x171717);XFillRectangle(d,back,gc,MARGIN,4,width-2*MARGIN-8,29);int bx=std::max(MARGIN+104,width-66);const int query_room=std::max(20,width-154-MARGIN-24);std::string shown_query="/ "+query;if(tw(font,shown_query)>query_room){shown_query="/ "+query;while(shown_query.size()>2&&tw(font,shown_query+"…")>query_room){size_t cut=shown_query.size()-1;while(cut>0&&((unsigned char)shown_query[cut]&0xc0)==0x80)--cut;shown_query.resize(cut);}if(tw(font,shown_query+"…")<=query_room)shown_query+="…";}drawstr(font,white,shown_query,MARGIN+7,(HEADER_H+font->ascent-font->descent)/2);XSetForeground(d,gc,case_insensitive?0xbdbdbd:0x444444);XDrawRectangle(d,back,gc,bx,11,10,10);if(case_insensitive){XSetForeground(d,gc,0xffffff);XDrawLine(d,back,gc,bx+2,16,bx+4,19);XDrawLine(d,back,gc,bx+4,19,bx+9,12);}drawstr(font,muted,"Aa",bx+16,(HEADER_H+font->ascent-font->descent)/2);}
  if(lines.empty()&&loading.load())drawstr(font,muted,"Loading document…",MARGIN,HEADER_H+MARGIN+font->ascent);
  int first=-1,last=-1;for(size_t i=0;i<lines.size();++i){int y=lines[i].y-scroll;int extent=std::max(70,lines[i].height);if(y+extent>0&&y-extent<height){if(first<0)first=(int)i;last=(int)i;}}
  for(int i=std::max(0,first);i<=last;++i){auto&l=lines[(size_t)i];int y=l.y-scroll;auto&b=blocks[(size_t)l.block];
   if(l.image){Image*im=load_image(b.url);if(im&&l.image_w>0&&l.image_h>0){XImage*scaled=scaled_image(*im,l.image_w,l.image_h);if(scaled)XPutImage(d,back,gc,scaled,0,0,MARGIN,y,(unsigned)l.image_w,(unsigned)l.image_h);}else drawstr(font,muted,l.text,MARGIN,y+FONT_SIZE);continue;}
   if(b.kind==Kind::Rule){XSetForeground(d,gc,0x555555);XDrawLine(d,back,gc,MARGIN,y,width-MARGIN-8,y);continue;}
   XftFont*f=l.code?codefont:(b.kind==Kind::Heading?heading_font(b.level):font);int x=MARGIN+(l.code?42:0);
   if(l.code){XSetForeground(d,gc,0x151515);XFillRectangle(d,back,gc,MARGIN,y-CODE_SIZE,width-2*MARGIN-8,CODE_SIZE+LINE_GAP);char num[24];std::snprintf(num,sizeof(num),"%d",l.code_line);drawstr(codefont,muted,num,MARGIN+5,y);}
   if(l.table_row){
    XSetForeground(d,gc,l.table_header?0x202020:0x090909);XFillRectangle(d,back,gc,MARGIN,y-f->ascent,width-2*MARGIN-8,std::max(f->ascent+f->descent,l.height)+LINE_GAP);
    const bool has_selection=sel_a>=0&&sel_b>=0&&i>=std::min(sel_a,sel_b)&&i<=std::max(sel_a,sel_b);
    int sel_lo=0,sel_hi=0;if(has_selection){bool forward=sel_a<=sel_b;sel_lo=i==std::min(sel_a,sel_b)?(forward?sel_char_a:sel_char_b):0;sel_hi=i==std::max(sel_a,sel_b)?(forward?sel_char_b:sel_char_a):(int)l.text.size();sel_lo=std::clamp(sel_lo,0,(int)l.text.size());sel_hi=std::clamp(sel_hi,sel_lo,(int)l.text.size());}
    int cx=MARGIN,global=0;
    for(size_t ci=0;ci<l.table_cells.size();++ci){
     const std::string&cell=l.table_cells[ci];VisualLine cell_line;cell_line.text=cell;cell_line.block=l.block;if(ci<l.table_spans.size())cell_line.spans=l.table_spans[ci];
     int cw=ci<l.table_widths.size()?l.table_widths[ci]:80;int twd=measure_prefix(cell_line,(int)cell.size());int tx=cx+7;int al=ci<l.table_alignments.size()?l.table_alignments[ci]:0;if(al==1)tx=cx+(cw-twd)/2;else if(al==2)tx=cx+cw-twd-7;
     for(size_t mi=0;mi<matches.size();++mi){const Match&m=matches[mi];if(m.line!=(int)i)continue;int a=std::max(m.pos,global),z=std::min(m.pos+m.len,global+(int)cell.size());if(z>a){int local_a=a-global,local_b=z-global;int hx=tx+measure_prefix(cell_line,local_a);int hw=measure_range(cell_line,local_a,local_b);XSetForeground(d,gc,(int)mi==match_index?0x555555:0x303030);XFillRectangle(d,back,gc,hx,y-f->ascent,std::max(1,hw),f->ascent+f->descent);}}
     draw_spans(cell_line,tx,y);
     if(has_selection){int a=std::max(sel_lo,global),z=std::min(sel_hi,global+(int)cell.size());if(z>a){int local_a=a-global,local_b=z-global;int hx=tx+measure_prefix(cell_line,local_a);int hw=measure_range(cell_line,local_a,local_b);XSetForeground(d,gc,0x383838);XFillRectangle(d,back,gc,hx,y-f->ascent,std::max(1,hw),f->ascent+f->descent);draw_selected_range(cell_line,local_a,local_b,hx,y);}}
     if(ci){XSetForeground(d,gc,0x333333);XDrawLine(d,back,gc,cx,y-f->ascent,cx,y-f->ascent+std::max(f->ascent+f->descent,l.height));}cx+=cw;global+=(int)cell.size()+3;
    }
    XSetForeground(d,gc,0x333333);XDrawLine(d,back,gc,MARGIN,y-f->ascent+std::max(f->ascent+f->descent,l.height)+2,width-MARGIN-8,y-f->ascent+std::max(f->ascent+f->descent,l.height)+2);continue;
   }
   // Search hit backgrounds are drawn before text; the active result is brighter.
   for(size_t mi=0;mi<matches.size();++mi){const Match&m=matches[mi];if(m.line!=i)continue;int hx=MARGIN+(l.code?42:0)+measure_prefix(l,m.pos);int hw=measure_range(l,m.pos,m.pos+m.len);XSetForeground(d,gc,(int)mi==match_index?0x555555:0x303030);XFillRectangle(d,back,gc,hx,y-f->ascent,std::max(1,hw),f->ascent+f->descent);}
   draw_spans(l,x,y);
   if(sel_a>=0&&sel_b>=0&&i>=std::min(sel_a,sel_b)&&i<=std::max(sel_a,sel_b)){int lo=i==std::min(sel_a,sel_b)?(sel_a<sel_b?sel_char_a:(sel_a>sel_b?sel_char_b:std::min(sel_char_a,sel_char_b))):0;int hi=i==std::max(sel_a,sel_b)?(sel_a<sel_b?sel_char_b:(sel_a>sel_b?sel_char_a:std::max(sel_char_a,sel_char_b))):(int)l.text.size();lo=std::clamp(lo,l.selectable_start,(int)l.text.size());hi=std::clamp(hi,lo,(int)l.text.size());if(hi>lo){int x0=MARGIN+(l.code?42:0)+measure_prefix(l,lo);int sw=measure_range(l,lo,hi);XSetForeground(d,gc,0x383838);XFillRectangle(d,back,gc,x0,y-f->ascent,std::max(1,sw),f->ascent+f->descent);draw_selected_range(l,lo,hi,x0,y);}}
  }
  if(content_h>height-HEADER_H){int top=HEADER_H+3,track=std::max(1,height-top-18),view=std::max(1,height-HEADER_H),range=std::max(1,content_h-view);int thumb=std::clamp(track*view/std::max(view,content_h),24,track);int ty=top+(track-thumb)*scroll/range;XSetForeground(d,gc,0x222222);XFillRectangle(d,back,gc,width-6,top,2,track);XSetForeground(d,gc,0xbdbdbd);XFillRectangle(d,back,gc,width-7,ty,4,thumb);int pct=std::clamp(scroll*100/range,0,100);char pbuf[16];std::snprintf(pbuf,sizeof(pbuf),"%d%%",pct);drawstr(font,muted,pbuf,width-43,height-8);}
  if(search_active){char m[48];if(matches.empty())std::snprintf(m,sizeof(m),"0 matches");else std::snprintf(m,sizeof(m),"%d/%zu",match_index<0?0:match_index+1,matches.size());drawstr(font,muted,m,width-154,(HEADER_H+font->ascent-font->descent)/2);}
  XCopyArea(d,back,win,gc,0,0,(unsigned)width,(unsigned)height,0,0);
  XFlush(d);
 }
 int hit_line(int y){int best=-1,dist=999999;for(size_t i=0;i<lines.size();++i){int q=std::abs(lines[i].y-scroll-y);if(q<dist){dist=q;best=(int)i;}}return best;}
 int hit_char(int li,int x){
  if(li<0)return 0;
  auto&l=lines[(size_t)li];
  if(l.table_row){int cx=MARGIN,global=0;for(size_t ci=0;ci<l.table_cells.size();++ci){const std::string&cell=l.table_cells[ci];VisualLine cell_line;cell_line.text=cell;cell_line.block=l.block;if(ci<l.table_spans.size())cell_line.spans=l.table_spans[ci];int cw=ci<l.table_widths.size()?l.table_widths[ci]:80;int twd=measure_prefix(cell_line,(int)cell.size()),tx=cx+7,al=ci<l.table_alignments.size()?l.table_alignments[ci]:0;if(al==1)tx=cx+(cw-twd)/2;else if(al==2)tx=cx+cw-twd-7;if(x>=cx&&x<=cx+cw){int best=0;for(size_t j=0;j<=cell.size();){if(tx+measure_prefix(cell_line,(int)j)>=x){best=(int)j;break;}best=(int)j;if(j==cell.size())break;unsigned char c=(unsigned char)cell[j];j=std::min(cell.size(),j+(c<0x80?1:(c<0xe0?2:(c<0xf0?3:4))));}return global+best;}cx+=cw;global+=(int)cell.size()+3;}return global;}
  int left=MARGIN+(l.code?42:0),best=l.selectable_start;for(size_t i=(size_t)l.selectable_start;i<=l.text.size();){if(left+measure_prefix(l,(int)i)>=x){best=(int)i;break;}best=(int)i;if(i==l.text.size())break;unsigned char c=(unsigned char)l.text[i];size_t n=c<0x80?1:(c<0xe0?2:(c<0xf0?3:4));i=std::min(l.text.size(),i+n);}return best;
 }
 std::string selected_text(){if(sel_a<0||sel_b<0)return {};int first=std::min(sel_a,sel_b),last=std::max(sel_a,sel_b);std::string s;for(int i=first;i<=last&&i<(int)lines.size();++i){bool forward=sel_a==sel_b?(sel_char_a<=sel_char_b):(sel_a<sel_b);int lo=i==first?(forward?sel_char_a:sel_char_b):0;int hi=i==last?(forward?sel_char_b:sel_char_a):(int)lines[(size_t)i].text.size();lo=std::clamp(lo,lines[(size_t)i].selectable_start,(int)lines[(size_t)i].text.size());hi=std::clamp(hi,lo,(int)lines[(size_t)i].text.size());s+=lines[(size_t)i].text.substr((size_t)lo,(size_t)(hi-lo));if(i<last)s+='\n';}return s;}
 void copy(){if(selected_text().empty())return;XSetSelectionOwner(d,clipboard,win,CurrentTime);XSetSelectionOwner(d,primary,win,CurrentTime);}
 void key(XKeyEvent&e){
  KeySym k;char buf[64]{};int n=XLookupString(&e,buf,sizeof(buf),&k,nullptr);bool ctrl=(e.state&ControlMask)!=0,shift=(e.state&ShiftMask)!=0;
  if(k==XK_F5){reload_document();return;}
  if(ctrl&&(k==XK_plus||k==XK_equal||k==XK_KP_Add)){zoom(10);return;}
  if(ctrl&&(k==XK_minus||k==XK_KP_Subtract)){zoom(-10);return;}
  if(ctrl&&k==XK_0){zoom(100-ZOOM_PERCENT);return;}
  if(ctrl&&k==XK_f){query.clear();search_active=true;match_index=-1;rebuild_matches();return;}
  if(ctrl&&(k==XK_c||k==XK_Insert)){copy();return;}
  if(k==XK_Escape){if(search_active){search_active=false;query.clear();matches.clear();match_index=-1;}else{sel_a=sel_b=-1;}return;}
  if(!search_active&&k==XK_slash){query.clear();search_active=true;rebuild_matches();return;}
  if(k==XK_F3){jump_match(shift?-1:1);return;}
  if(search_active){
   if(k==XK_Return||k==XK_KP_Enter){jump_match(shift?-1:1);return;}
   if(k==XK_BackSpace){if(!query.empty()){size_t p=query.size()-1;while(p>0&&((unsigned char)query[p]&0xc0)==0x80)--p;query.erase(p);rebuild_matches(true);}return;}
   if(!ctrl&&n>0){query.append(buf,(size_t)n);rebuild_matches(true);return;}
   if(k==XK_Up){jump_match(-1);return;}if(k==XK_Down){jump_match(1);return;}
   return;
  }
  if(k==XK_Down)scroll+=SCROLL_STEP;else if(k==XK_Up)scroll-=SCROLL_STEP;else if(k==XK_Next)scroll+=height-HEADER_H-30;else if(k==XK_Prior)scroll-=height-HEADER_H-30;else if(k==XK_Home)scroll=0;else if(k==XK_End)scroll=content_h-(height-HEADER_H);
  scroll=std::clamp(scroll,0,std::max(0,content_h-(height-HEADER_H)));
 }
 void handle_event(XEvent&e,bool&redraw,bool&relayout){
  switch(e.type){
   case Expose:if(!e.xexpose.count)redraw=true;break;
   case ConfigureNotify:if(e.xconfigure.window==win){width=std::max(1,e.xconfigure.width);height=std::max(1,e.xconfigure.height);relayout=true;redraw=true;}break;
   case ClientMessage:if((Atom)e.xclient.data.l[0]==wm_delete)running=false;break;
   case KeyPress:key(e.xkey);redraw=true;break;
   case ButtonPress:
    if(e.xbutton.button==Button4){if(e.xbutton.state&(ControlMask|ShiftMask))zoom(10);else scroll-=SCROLL_STEP;}
    else if(e.xbutton.button==Button5){if(e.xbutton.state&(ControlMask|ShiftMask))zoom(-10);else scroll+=SCROLL_STEP;}
    else if(e.xbutton.button==Button1){
     if(search_active&&e.xbutton.y<HEADER_H&&e.xbutton.x>=width-82){case_insensitive=!case_insensitive;rebuild_matches(true);}
     else if(e.xbutton.x>width-14&&e.xbutton.y>=HEADER_H){int top=HEADER_H+3,track=std::max(1,height-top-18);drag_scroll=true;drag_y=e.xbutton.y;drag_scroll_start=scroll;int range=std::max(1,content_h-(height-HEADER_H));scroll=std::clamp((e.xbutton.y-top)*range/track,0,range);}
     else if(e.xbutton.y>=HEADER_H){press_x=e.xbutton.x;press_y=e.xbutton.y;int li=hit_line(e.xbutton.y);pressed_link=li>=0?link_at(lines[(size_t)li],e.xbutton.x):std::string{};selecting=true;sel_a=sel_b=li;sel_char_a=sel_char_b=hit_char(sel_a,e.xbutton.x);}
    }
    scroll=std::clamp(scroll,0,std::max(0,content_h-(height-HEADER_H)));redraw=true;break;
   case MotionNotify:
    if(selecting){sel_b=hit_line(e.xmotion.y);sel_char_b=hit_char(sel_b,e.xmotion.x);redraw=true;}
    else if(drag_scroll){int top=HEADER_H+3,track=std::max(1,height-top-18),range=std::max(0,content_h-(height-HEADER_H));scroll=std::clamp(drag_scroll_start+(e.xmotion.y-drag_y)*range/track,0,range);redraw=true;}
    break;
   case ButtonRelease:if(e.xbutton.button==Button1){if(selecting){if(std::abs(e.xbutton.x-press_x)<4&&std::abs(e.xbutton.y-press_y)<4&&!pressed_link.empty())open_link(pressed_link);else XSetSelectionOwner(d,primary,win,CurrentTime);}pressed_link.clear();selecting=false;drag_scroll=false;redraw=true;}break;
   case SelectionRequest:{auto&r=e.xselectionrequest;XEvent reply{};reply.xselection.type=SelectionNotify;reply.xselection.display=d;reply.xselection.requestor=r.requestor;reply.xselection.selection=r.selection;reply.xselection.target=r.target;reply.xselection.time=r.time;reply.xselection.property=None;std::string val=selected_text();if(r.target==targets){Atom a[]={utf8,text_atom,XA_STRING};XChangeProperty(d,r.requestor,r.property,XA_ATOM,32,PropModeReplace,(unsigned char*)a,3);reply.xselection.property=r.property;}else if(r.target==utf8||r.target==text_atom||r.target==XA_STRING){XChangeProperty(d,r.requestor,r.property,r.target,8,PropModeReplace,(unsigned char*)val.data(),(int)val.size());reply.xselection.property=r.property;}XSendEvent(d,r.requestor,False,0,&reply);break;}
  }
 }
 void loop(){
  while(running){
   pollfd fds[2]{{ConnectionNumber(d),POLLIN,0},{wake_pipe[0],POLLIN,0}};
   int nfds=wake_pipe[0]>=0?2:1;int pr=poll(fds,nfds,-1);
   if(pr<0&&errno==EINTR)continue;
   if(nfds==2&&(fds[1].revents&POLLIN)){drain_loader();render();}
   bool redraw=false,relayout=false;
   while(XPending(d)){XEvent e;XNextEvent(d,&e);handle_event(e,redraw,relayout);}
   if(relayout){clamp_window();layout();}
   if(redraw||relayout)render();
  }
  if(loader.joinable())loader.join();
  for(auto &t:retired_loaders)if(t.joinable())t.join();
  for(auto &entry:remote_files)if(!entry.second.empty())unlink(entry.second.c_str());
  if(wake_pipe[0]>=0)close(wake_pipe[0]);if(wake_pipe[1]>=0)close(wake_pipe[1]);
 }

};
}
int main(int argc,char**argv){
 std::string path=argc>1?argv[1]:"";
 const std::string demo=R"MD(# X11MD

A fast native Markdown reader for Linux.

## Features

- Custom C++20 parser
- Native X11 and Xft rendering
- Code block line numbers and syntax colors
- PNG images and GFM-style tables
- Character-level text selection

| Feature | Status |
|:--|--:|
| Markdown | Growing |
| Images | PNG / JPEG / GIF / WebP / BMP |
| Tables | GFM |

```cpp
#include <iostream>
int main() {
    // Native Linux
    std::cout << "Hello, Linux!\\n";
}
```

**No browser. No toolkit. Just X11.**
)MD";
 App app;
 if(!path.empty())app.image_base=std::filesystem::absolute(path).parent_path();
 app.init();
 app.start_loader(path,demo);
 app.render();
 app.loop();
 return 0;
}
