#!/usr/bin/env python3
"""Check actual text-track predicates, readiness gate and notification bodies.

Media/DOM services are bounded adapters; registered browser tests exercise real
network-pending tracks. This host check does not certify native playback.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def method(source, marker):
    start = source.index(marker)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--media-source', type=Path)
    parser.add_argument('--track-source', type=Path)
    parser.add_argument('--element-source', type=Path)
    args = parser.parse_args()
    track = (ROOT / 'dom/media/TextTrack.cpp').read_text()
    notify = (args.track_source or ROOT / 'dom/media/TextTrack.cpp').read_text()
    element = (args.element_source or ROOT / 'dom/html/HTMLTrackElement.cpp').read_text()
    media = (args.media_source or ROOT / 'dom/html/HTMLMediaElement.cpp').read_text()
    begin = media.index('  if (nextFrameStatus == NEXT_FRAME_UNAVAILABLE_BUFFERING)')
    end = media.index('  if (mDownloadSuspendedByCache', begin)
    code = r'''
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
using nsAutoString=std::string;
constexpr int kNameSpaceID_None=0;
struct nsGkAtoms {static constexpr int src=0;};
enum class TextTrackMode {Disabled,Hidden,Showing};
enum TextTrackReadyState {NotLoaded,Loading,Loaded,FailedToLoad};
struct Element {bool hasSrc=true;bool GetAttr(int,int,nsAutoString&){return hasSrc;}};
class TextTrack;class TextTrackList;class TextTrackManager;
class HTMLMediaElement {
public:
 enum {NEXT_FRAME_UNAVAILABLE_BUFFERING=0,NEXT_FRAME_AVAILABLE=1};
 int nextFrameStatus=NEXT_FRAME_AVAILABLE,state=0,updates=0,removals=0;
 TextTrackManager* mTextTrackManager=nullptr;
 void ChangeReadyState(int s){state=s;}
 void RemoveTextTrack(TextTrack*,bool=false){removals++;}
 void UpdateReadyState(){updates++;}
 void UpdateReadyStateInternal();
};
struct nsIDOMHTMLMediaElement {static constexpr int HAVE_CURRENT_DATA=2;};
class TextTrack {
public:
 TextTrackMode mMode=TextTrackMode::Hidden;TextTrackReadyState mReadyState=NotLoaded;
 Element* mTrackElement=nullptr;TextTrackList* mTextTrackList=nullptr;
 bool IsLoaded();void SetReadyState(TextTrackReadyState);
};
class TextTrackList {
public:
 std::vector<TextTrack*> mTextTracks;HTMLMediaElement* media=nullptr;
 unsigned Length(){return mTextTracks.size();}HTMLMediaElement* GetMediaElement(){return media;}
 bool AreTextTracksLoaded();
};
class TextTrackManager {public:TextTrackList* mTextTracks=nullptr;bool IsLoaded();};
struct nsGenericHTMLElement {static void UnbindFromTree(bool,bool){}};
class HTMLTrackElement {public:HTMLMediaElement* mMediaParent=nullptr;TextTrack* mTrack=nullptr;void UnbindFromTree(bool,bool);};
TRACK_PREDICATE
LIST_PREDICATE
MANAGER_PREDICATE
void HTMLMediaElement::UpdateReadyStateInternal(){GATE ChangeReadyState(4);}
void NOTIFY
void UNBIND
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
int main(){
 TextTrack track;Element element;track.mTrackElement=&element;
 TextTrackList list;list.mTextTracks.push_back(&track);
 TextTrackManager manager;manager.mTextTracks=&list;
 HTMLMediaElement media;media.mTextTrackManager=&manager;
 unsigned cases=0;
 for(auto mode:{TextTrackMode::Disabled,TextTrackMode::Hidden,TextTrackMode::Showing})
 for(auto ready:{NotLoaded,Loading,Loaded,FailedToLoad})
 for(bool hasElement:{false,true})for(bool hasSrc:{false,true})for(bool buffering:{false,true}){
  track.mMode=mode;track.mReadyState=ready;track.mTrackElement=hasElement?&element:nullptr;element.hasSrc=hasSrc;
  bool loaded=mode==TextTrackMode::Disabled || (hasElement&&!hasSrc) || ready>=Loaded;
  check(track.IsLoaded()==loaded,"individual track readiness");
  check(list.AreTextTracksLoaded()==loaded&&manager.IsLoaded()==loaded,"propagate track readiness");
  media.nextFrameStatus=buffering?0:1;media.UpdateReadyStateInternal();
  check(media.state==((buffering||!loaded)?2:4),"loading text tracks must gate future/enough media data");cases++;
 }
 list.mTextTracks.clear();check(manager.IsLoaded(),"empty track list cannot block");
 manager.mTextTracks=nullptr;check(manager.IsLoaded(),"missing list cannot block");
 track.mTextTrackList=&list;list.media=&media;
 for(auto ready:{NotLoaded,Loading,Loaded,FailedToLoad}){
  media.updates=media.removals=0;track.SetReadyState(ready);
  check(media.updates==(ready>=Loaded?1:0)&&media.removals==(ready>=Loaded?1:0),"completion/error refresh readiness once");
 }
 track.mTextTrackList=nullptr;track.SetReadyState(Loaded);
 HTMLTrackElement child;child.mTrack=&track;child.mMediaParent=&media;
 media.updates=media.removals=0;child.UnbindFromTree(true,false);
 check(media.updates==0&&child.mMediaParent==&media,"non-parent unbind is inert");
 child.UnbindFromTree(true,true);
 check(media.updates==1&&media.removals==1&&!child.mMediaParent,"removal refreshes readiness once");
 child.UnbindFromTree(true,true);check(media.updates==1,"repeated unbind is inert");
 child.mMediaParent=&media;child.mTrack=nullptr;child.UnbindFromTree(true,true);
 check(media.updates==1&&!child.mMediaParent,"missing track is safe");
 std::printf("PASS: %u actual predicate/gate states plus completion/error/removal notification bodies\n",cases);
}
'''
    code = code.replace('TRACK_PREDICATE', 'bool ' + method(track, 'TextTrack::IsLoaded()'))
    code = code.replace('LIST_PREDICATE', 'bool ' + method((ROOT / 'dom/media/TextTrackList.cpp').read_text(), 'TextTrackList::AreTextTracksLoaded()'))
    code = code.replace('MANAGER_PREDICATE', 'bool ' + method((ROOT / 'dom/html/TextTrackManager.cpp').read_text(), 'TextTrackManager::IsLoaded()'))
    code = code.replace('GATE', media[begin:end])
    code = code.replace('NOTIFY', method(notify, 'TextTrack::SetReadyState(TextTrackReadyState'))
    code = code.replace('UNBIND', method(element, 'HTMLTrackElement::UnbindFromTree('))
    with tempfile.TemporaryDirectory(prefix='bluefox-track-readiness-') as directory:
        path = Path(directory) / 'probe.cpp'
        path.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
