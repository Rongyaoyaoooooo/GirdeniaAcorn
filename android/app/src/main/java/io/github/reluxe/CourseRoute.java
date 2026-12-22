package io.github.reluxe;

import java.io.*;
import java.nio.*;
import java.util.*;

// Read zone rectangles directly from the installed course, without a per-level table.
final class CourseRoute {
    static final class Zone {
        int x,y,w,h,area,goal=-1;
        float from,to,start,end;
        boolean mapped,vertical;
        final List<Door> doors=new ArrayList<>();
        float at(float x,float y) {
            float a=vertical?y:x;
            return start==end?from:from+(to-from)*Math.max(0,Math.min(1,(a-start)/(end-start)));
        }
        void set(Door in,int ex,int ey,float low,float high) {
            vertical=Math.abs(ey-in.y)>Math.abs(ex-in.x);
            start=vertical?in.y:in.x;end=vertical?ey:ex;
            from=low;to=high;mapped=true;
        }
        Zone() {}
        Zone(ByteBuffer b,int i,int a) {
            x=b.getShort(i)&65535; y=b.getShort(i+2)&65535;
            w=b.getShort(i+4)&65535; h=b.getShort(i+6)&65535;
            area=a;
        }
    }
    static final class Door {
        Zone zone;
        int x,y,to,type;
        boolean exit;
        Door target;
    }
    final ArrayList<Float> marks=new ArrayList<>();
    final TreeMap<Integer,Door> doors=new TreeMap<>();
    float total;
    final ArrayList<Zone> zones=new ArrayList<>();
    static CourseRoute load(File root, int world,int course,boolean luigi) {
        CourseRoute r=new CourseRoute();
        File f=new File(root,"extracted/reluxe/romfs/"+(luigi?"RDashRes/":"")+"Course/"+world+"-"+course+".sarc");
        try (RandomAccessFile in=new RandomAccessFile(f,"r")) {
            if(in.length()<40 || in.length()>8*1024*1024) return r;
            byte[] bytes=new byte[(int)in.length()];
            in.readFully(bytes);
            ByteBuffer b=ByteBuffer.wrap(bytes);
            if(b.getInt(0)!=0x53415243)return r;
            b.order(bytes[6]==-1?ByteOrder.LITTLE_ENDIAN:ByteOrder.BIG_ENDIAN);
            int count=b.getShort(26)&65535, base=b.getInt(12);
            for(int j=0;j<count;j++) {
                int node=32+j*16;
                int name=40+16*count+(b.getInt(node+4)&0xffffff)*4;
                int end=name;
                while(end<bytes.length && bytes[end]!=0 && end-name<40)end++;
                String s=new String(bytes,name,end-name,"US-ASCII");
                if(!s.matches("course/course[1-9]\\.bin")) continue;
                int area=s.charAt(13)-'0';
                int start=base+b.getInt(node+8),stop=base+b.getInt(node+12);
                ByteBuffer data=b.duplicate().order(ByteOrder.LITTLE_ENDIAN);
                int at=start+data.getInt(start+72),size=data.getInt(start+76);
                if(at<start || size<0 || size>28*256 || at+size>stop)continue;
                Map<Integer,Zone> local=new HashMap<>();
                for(int i=0;i+28<=size;i+=28){
                    Zone z=new Zone(data,at+i,area);
                    if(z.w>0 && z.h>0){r.zones.add(z);local.put(data.get(at+i+12)&255,z);}
                }
                // Deluxe records use 24-byte entrances, then 24-byte actors.
                for(int block=6;block<=7;block++){
                    at=start+data.getInt(start+block*8);size=data.getInt(start+block*8+4);
                    if(at<start||size<0||size>stop-at)continue;
                    for(int k=at;k+24<=at+size;k+=24){
                        Zone z=local.get(data.get(k+(block==6?13:16))&255);
                        if(z==null) continue;
                        if(block==7) {
                            if(data.getShort(k)==31)z.goal=data.getShort(k+2)&65535;
                            continue;
                        }
                        Door d=new Door(); d.zone=z;
                        d.x=data.getShort(k)&65535;d.y=data.getShort(k+2)&65535;
                        int dest=data.get(k+9)&255;
                        d.to=(dest==0?area:dest)*256+(data.get(k+10)&255);
                        d.type=data.get(k+11)&255; d.exit=(d.type!=0 || dest!=0) && (data.getShort(k+16)&128)==0;
                        z.doors.add(d);r.doors.put(area*256+(data.get(k+8)&255),d);
                    }
                }
            }
            r.connect();
        } catch (IOException|RuntimeException ignored) {r.zones.clear();}
        return r;
    }
    // Follow the ordinary flag route. Return pipes use the same coordinates
    // as the approach to the branch, including traversals back to area one.
    void connect(){
        Door first=doors.get(256);
        if(first==null)return;
        for(Door d:doors.values()) d.target=doors.get(d.to);
        // Some outdoor rooms contain both the opening and the flag beyond
        // a solid wall (1-2). Separate the two sides at the forced pipe.
        Zone start=first.zone;
        for(Door out:doors.values()){
            if(out.zone!=start || !out.exit || out.target==null || out.type!=5 ||
               out.x<first.x || out.x-first.x>640 || start.goal<=out.x)continue;
            Door landing=null;
            for(Door back:out.target.zone.doors)
                if(back.exit && back.target!=null && back.target.zone==start &&
                    back.target.x>out.x && back.target.x<start.goal &&
                    (landing==null || back.target.x<landing.x))landing=back.target;
            if(landing==null)continue;
            int cut=(landing.x+out.x)/2;
            Zone tail=new Zone();tail.x=cut;tail.y=start.y;tail.area=start.area;
            tail.w=start.x+start.w-cut;tail.h=start.h;tail.goal=start.goal;
            start.w=cut-start.x;start.goal=-1;
            for(Iterator<Door> it=start.doors.iterator();it.hasNext();){
                Door d=it.next();
                if(d.x>cut){it.remove();d.zone=tail;tail.doors.add(d);}
            }
            zones.add(tail);break;
        }
        Map<Zone,Door> parent=new HashMap<>();
        ArrayDeque<Zone> queue=new ArrayDeque<>();
        queue.add(first.zone);parent.put(first.zone,null);
        Zone goal=null;
        while(!queue.isEmpty()){
            Zone z=queue.remove();
            if(z.goal>=0){goal=z;break;}
            for(Door d:z.doors)if(d.exit && d.target!=null && !parent.containsKey(d.target.zone)){
                parent.put(d.target.zone,d);queue.add(d.target.zone);
            }
        }
        // Castles without a standard flag finish in a final room. Follow
        // the longest reachable chain rather than resetting at every door.
        if(goal==null){
            int longest=-1;
            for(Zone z:zones)if(parent.containsKey(z)){
                int len=0;
                for(Zone t=z;t!=first.zone;t=parent.get(t).zone)len++;
                if(len>longest){longest=len;goal=z;}
            }
            if(goal==null)return;
            goal.goal=goal.x+goal.w;
        }
        LinkedList<Door> path=new LinkedList<>();
        for(Zone z=goal;z!=first.zone;){
            Door d=parent.get(z);path.addFirst(d);z=d.zone;
        }
        Door enter=first;
        for(Door out:path){
            float len=Math.max(1,Math.max(Math.abs(enter.x-out.x),Math.abs(enter.y-out.y)));
            enter.zone.set(enter,out.x,out.y,total,total+len);
            total+=len;marks.add(total);
            enter=out.target;
        }
        float end=total+Math.max(1,Math.abs(goal.goal-enter.x));
        goal.set(enter,goal.goal,enter.y,total,end);total=end;
        for(Door d:doors.values())if(d.type==23 && !d.zone.mapped)
            d.zone.set(d,d.x,d.y,total,total);
        // Prefer a full detour between two known endpoints before projecting
        // dead ends. A ghost-house detour may cross several rooms.
        for(int pass=0;pass<zones.size();pass++){
            boolean changed=false;
            for(Door d:doors.values()){
                if(!d.zone.mapped || !d.exit || d.target==null || d.target.zone.mapped)continue;
                Zone branch=d.target.zone;
                float lo=d.zone.at(d.x,d.y);
                Map<Zone,Door> arrival=new LinkedHashMap<>();
                ArrayDeque<Door> search=new ArrayDeque<>();
                search.add(d.target);arrival.put(branch,d.target);
                Map<Zone,Door> previous=new HashMap<>();
                Door exit=null;
                while(!search.isEmpty() && exit==null){
                    Door in=search.remove();
                    for(Door back:in.zone.doors){
                        if(!back.exit || back.target==null || back.target.zone==in.zone)continue;
                        if(back.target.zone.mapped){exit=back;break;}
                        if(!arrival.containsKey(back.target.zone)){
                            previous.put(back.target.zone,back);
                            arrival.put(back.target.zone,back.target);
                            search.add(back.target);
                        }
                    }
                }
                if(exit!=null){
                    float target=exit.target.zone.at(exit.target.x,exit.target.y),dist=0;
                    LinkedList<Door> way=new LinkedList<>();
                    for(Door e=exit;e!=null;e=previous.get(e.zone)){
                        way.addFirst(e);dist+=distance(arrival.get(e.zone),e);
                    }
                    float pos=lo;
                    for(Door e:way){
                        Door in=arrival.get(e.zone);
                        float next=pos+(target-lo)*distance(in,e)/dist;
                        in.zone.set(in,e.x,e.y,pos,next);pos=next;
                    }
                    changed=true;
                }
                if(!branch.mapped && branch.goal>=0){branch.set(d.target,branch.goal,d.target.y,lo,total);changed=true;}
            }
            if(!changed){
                // Boss rooms, dead ends and one-way returns have one anchor.
                // Pin them to that doorway instead of jumping to the start.
                for(Door edge:doors.values()){
                    if(!edge.exit||edge.target==null)continue;
                    Door a=edge,b=edge.target;
                    if(!a.zone.mapped){a=edge.target;b=edge;}
                    if(!a.zone.mapped||b.zone.mapped)continue;
                    float pos=b.type==23?total:a.zone.at(a.x,a.y);
                    b.zone.set(b,b.x,b.y,pos,pos);changed=true;
                }
                if(!changed)break;
            }
        }
    }
    static float distance(Door a,Door b){
        return Math.max(1,Math.max(Math.abs(a.x-b.x),Math.abs(a.y-b.y)));
    }
    Zone current;
    float position;
    void update(int x,int y,int width) {
        Zone best=null;
        double cost=Double.MAX_VALUE;
        for(Zone z:zones) {
            double dx=Math.max(0,Math.abs(x-z.x-z.w*.5)+width*.5-z.w*.5);
            double dy=Math.max(0,Math.abs(y-z.y-z.h*.5)+width*.28125-z.h*.5);
            double d=dx*dx+dy*dy+(current==z?0:16);
            if(d<cost){cost=d;best=z;}
        }
        if(best==null||width<=0||cost>100000)return;
        current=best;
        if(!best.mapped || total<=0)return;
        // At a hard camera limit the character can still reach the pipe/flag.
        float coordX=x,coordY=y;
        if(!best.vertical){
            float low=best.x+width*.5f, high=best.x+best.w-width*.5f;
            if(x<=low+2)coordX=Math.min(best.start,best.end);
            if(x>=high-2)coordX=Math.max(best.start,best.end);
        }
        position=best.at(coordX,coordY)/total;
    }
}
