#!/usr/bin/env python3
"""Exercise actual locale negotiation, factory, XSLT and Unix policy bodies.

Chrome registry, observers, collation implementation and UTF conversion are
bounded adapters; native sorting and locale conversion require separate proof.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def method(source, signature):
    start = source.index(signature)
    cursor = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[cursor] == '{') - (source[cursor] == '}')
        cursor += 1
    return source[start:cursor]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--use-os-default', action='store_true')
    parser.add_argument('--canonicalize-variant', action='store_true')
    parser.add_argument('--omit-refresh-cache', action='store_true')
    parser.add_argument('--omit-posix-locale', action='store_true')
    parser.add_argument('--omit-xslt-language', action='store_true')
    args = parser.parse_args()
    locale = (ROOT / 'intl/locale/LocaleService.cpp').read_text()
    read = 'static void\n' + method(locale, 'ReadAppLocales(')
    methods = [method(locale, 'void\nLocaleService::GetAppLocales(nsTArray'), method(locale, 'void\nLocaleService::Refresh()'), 'nsresult\n' + method(locale, 'LocaleService::GetAppLocale(')]
    factory = (ROOT / 'intl/locale/nsCollation.cpp').read_text()
    default = 'nsresult ' + method(factory, 'nsCollationFactory::CreateCollation(')
    explicit = 'nsresult ' + method(factory, 'nsCollationFactory::CreateCollationForLocale(')
    unix = method((ROOT / 'intl/locale/unix/nsCollationUnix.cpp').read_text(), 'nsresult nsCollationUnix::Initialize(')
    xslt = method((ROOT / 'dom/xslt/xslt/txXPathResultComparator.cpp').read_text(), 'nsresult txResultStringComparator::init(')
    if args.use_os_default:
        default = default.replace('mozilla::intl::LocaleService::GetInstance()->GetAppLocale(appLocale);', 'appLocale.AssignLiteral("os-LC_COLLATE");')
    if args.canonicalize_variant:
        read = read.replace('"global"), false, uaLangTag)', '"global"), true, uaLangTag)')
    if args.omit_refresh_cache:
        methods[1] = methods[1].replace('mAppLocales = Move(newLocales);', '')
    if args.omit_posix_locale:
        unix = unix.replace('nsPosixLocale::GetPlatformLocale(localeStr, mLocale);', '')
    if args.omit_xslt_language:
        xslt = xslt.replace('CreateCollationForLocale(NS_ConvertUTF16toUTF8(aLanguage),', 'CreateCollationForLocale(NS_ConvertUTF16toUTF8(nsCString("wrong")),')
    common = r'''
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>
using nsresult=int;constexpr int NS_OK=0;static bool NS_FAILED(int r){return r<0;}
#define NS_ENSURE_SUCCESS(v,r) do{if(NS_FAILED(v))return r;}while(0)
#define NS_ASSERTION(...) do{}while(0)
static unsigned checks=0;static void check(bool v,const char*m){checks++;if(!v){std::fprintf(stderr,"FAIL %s\n",m);std::exit(1);}}
struct nsCString:std::string{using std::string::string;nsCString(){}nsCString(const std::string&s):std::string(s){}bool IsEmpty()const{return empty();}bool EqualsLiteral(const char*s)const{return *this==s;}void AssignLiteral(const char*s){assign(s);}void Assign(char c){assign(1,c);}const char*get()const{return c_str();}bool LowerCaseEqualsLiteral(const char*s)const{auto v=std::string(*this);for(char&c:v)c=std::tolower(static_cast<unsigned char>(c));return v==s;}};
using nsAutoCString=nsCString;using nsAutoString=nsCString;using nsACString=nsCString;using nsAFlatString=nsCString;
struct NS_ConvertUTF8toUTF16:nsCString{explicit NS_ConvertUTF8toUTF16(const nsCString&s):nsCString(s){}};
struct NS_ConvertUTF16toUTF8:nsCString{explicit NS_ConvertUTF16toUTF8(const nsCString&s):nsCString(s){}};
#define NS_LITERAL_CSTRING(s) nsCString(s)
template<class T>struct nsTArray:std::vector<T>{bool IsEmpty()const{return this->empty();}void AppendElement(const T&v){this->push_back(v);}unsigned Length()const{return this->size();}};
template<class T>T&& Move(T&v){return std::move(v);}template<class T>using nsCOMPtr=T*;
template<class T>T** getter_AddRefs(T*&p){p=nullptr;return &p;}
struct nsIToolkitChromeRegistry{nsCString selected;void GetSelectedLocale(const nsCString&,bool canonical,nsCString&out){out=selected;if(canonical&&out=="ja-JP-mac")out="ja-JP-x-variant-mac";}};
struct nsIObserverService{unsigned notices=0;void NotifyObservers(void*,const char*topic,void*){check(std::string(topic)=="intl:app-locales-changed","correct observer topic");notices++;}};
static nsIToolkitChromeRegistry registry;static nsIObserverService observer;static bool hasRegistry=true,hasObserver=true;
namespace mozilla{namespace services{static nsIToolkitChromeRegistry*GetToolkitChromeRegistryService(){return hasRegistry?&registry:nullptr;}static nsIObserverService*GetObserverService(){return hasObserver?&observer:nullptr;}}}
struct LocaleService{nsTArray<nsCString>mAppLocales;static LocaleService*GetInstance();void GetAppLocales(nsTArray<nsCString>&);void Refresh();nsresult GetAppLocale(nsACString&);};
static LocaleService service;LocaleService*LocaleService::GetInstance(){return &service;}namespace mozilla{namespace intl{using ::LocaleService;}}
struct nsICollation{nsCString initialized;int Initialize(const nsACString&s){initialized=s;return 0;}};
static bool failCreate=false;constexpr int kCollationCID=1;
static int CallCreateInstance(int,nsICollation**out){if(failCreate)return -1;*out=new nsICollation;return 0;}
struct nsCollationFactory{int CreateCollation(nsICollation**);int CreateCollationForLocale(const nsACString&,nsICollation**);};using nsICollationFactory=nsCollationFactory;
static nsCollationFactory collationFactory;constexpr int NS_COLLATIONFACTORY_CONTRACTID=1;
static nsCollationFactory*do_CreateInstance(int,nsresult*out){*out=0;return &collationFactory;}
struct txResultStringComparator{nsICollation*mCollation=nullptr;int init(const nsAFlatString&);};
struct nsCollation{nsCString charset;void SetCharset(const char*s){charset=s;}};
struct nsPosixLocale{static void GetPlatformLocale(const nsCString&s,nsCString&out){out="POSIX("+s+")";}};
struct nsIPlatformCharset{int GetDefaultCharsetForLocale(const nsCString&,nsAutoCString&out){out="UTF-8";return 0;}};
static nsIPlatformCharset charset;constexpr int NS_PLATFORMCHARSET_CONTRACTID=2;
static nsIPlatformCharset*do_GetService(int,nsresult*out){*out=0;return &charset;}
static bool NS_SUCCEEDED(int r){return r>=0;}
struct nsCollationUnix{nsCollation*mCollation=nullptr;nsCString mLocale;~nsCollationUnix(){delete mCollation;}int Initialize(const nsACString&);};
'''
    tail = r'''
int main(){
 for(bool registryPresent:{false,true})for(bool observerPresent:{false,true})for(const char*selected:{"","en-US","pl","ja-JP-mac","zh-Hans-HK"}){
  service.mAppLocales.clear();hasRegistry=registryPresent;hasObserver=observerPresent;registry.selected=selected;observer.notices=0;
  nsCString expected=registryPresent&&*selected?selected:"en-US",actual;service.GetAppLocale(actual);check(actual==expected,"default follows raw app locale, not OS/canonicalized tag");
  nsTArray<nsCString>all;service.GetAppLocales(all);check(all[0]==expected&&all.back()=="en-US","ordered app locale fallback");check(std::count(all.begin(),all.end(),nsCString("en-US"))==1,"English fallback occurs once");
  nsICollation*coll=nullptr;check(collationFactory.CreateCollation(&coll)==0&&coll->initialized==expected,"default factory forwards app-selected locale");delete coll;
  collationFactory.CreateCollationForLocale(nsCString("explicit-locale"),&coll);check(coll->initialized=="explicit-locale","explicit factory preserves caller locale");delete coll;
  txResultStringComparator empty;check(empty.init(nsCString())==0&&empty.mCollation->initialized==expected,"XSLT empty lang selects application locale");delete empty.mCollation;
  txResultStringComparator explicitSort;check(explicitSort.init(nsCString("ja-JP-mac"))==0&&explicitSort.mCollation->initialized=="ja-JP-mac","XSLT explicit lang forwarded unchanged");delete explicitSort.mCollation;
  registry.selected="fr";service.GetAppLocale(actual);check(actual==expected,"locale cache remains stable before refresh");service.Refresh();service.GetAppLocale(actual);check(actual==(registryPresent?"fr":"en-US"),"refresh updates locale cache");
  unsigned before=observer.notices;service.Refresh();check(observer.notices==before,"unchanged locale sends no redundant notice");check(observer.notices==unsigned(registryPresent&&observerPresent),"only actual locale change notifies observers");
 }
 for(const char*value:{"en_US","pl","ja-JP-mac"}){nsCollationUnix unix;check(unix.Initialize(nsCString(value))==0,"Unix initialized");check(unix.mLocale==nsCString("POSIX(")+(std::string(value)=="en_US"?"C":value)+")","explicit Unix locale is assigned before DoSetLocale use");check(unix.mCollation->charset=="UTF-8","charset setup retained");}
 failCreate=true;nsICollation*result=nullptr;check(collationFactory.CreateCollationForLocale(nsCString("pl"),&result)==-1&&result==nullptr,"collation allocation failure propagates");
 std::printf("PASS %u actual locale/factory/XSLT/Unix policy checks; bounded adapters\n",checks);
}
'''
    with tempfile.TemporaryDirectory(prefix='bluefox54-locale-policy-') as directory:
        path = Path(directory) / 'probe.cpp'
        binary = Path(directory) / 'probe'
        path.write_text(common + read + '\n' + '\n'.join(methods) + '\n' + default + '\n' + explicit + '\n' + unix + '\n' + xslt + tail)
        subprocess.run(['c++', '-std=c++17', str(path), '-o', str(binary)], check=True)
        return subprocess.run([str(binary)]).returncode


if __name__ == '__main__':
    raise SystemExit(main())
