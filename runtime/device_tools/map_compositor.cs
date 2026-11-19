// Fixed-purpose local image worker. Geographic inverse sampling, never screenshots.
using System;
using System.IO;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Web.Script.Serialization;
using System.Collections.Generic;
public sealed class GrgLayerSpec { public string path; public double[][] corners; public string color; }
public sealed class GrgRequest { public GrgLayerSpec[] layers; public int z,x,y; public bool mercator; public string tile; }
public static class AscentGrgWorker {
 sealed class Layer {
  public int w,h; public byte[] pixels; public double[] transform; public double a,r,g,b;
 }
 static JavaScriptSerializer json=new JavaScriptSerializer { MaxJsonLength=32*1024*1024 };
 static void Send(object o) { Console.WriteLine(json.Serialize(o)); Console.Out.Flush(); }
 // Gaussian elimination gives geographic lon/lat -> image UV homography.
 static double[] Transform(double[][] corners) {
  double[,] a=new double[8,9]; double[][] uv={new double[]{0,1},new double[]{1,1},new double[]{1,0},new double[]{0,0}};
  for(int i=0;i<4;i++) { double x=corners[i][0],y=corners[i][1],u=uv[i][0],v=uv[i][1]; int k=i*2;
   a[k,0]=x;a[k,1]=y;a[k,2]=1;a[k,6]=-u*x;a[k,7]=-u*y;a[k,8]=u;
   a[k+1,3]=x;a[k+1,4]=y;a[k+1,5]=1;a[k+1,6]=-v*x;a[k+1,7]=-v*y;a[k+1,8]=v;
  }
  for(int k=0;k<8;k++) { int pivot=k;for(int j=k+1;j<8;j++)if(Math.Abs(a[j,k])>Math.Abs(a[pivot,k]))pivot=j;
   if(Math.Abs(a[pivot,k])<1e-14)throw new Exception("Degenerate GRG placement.");
   for(int j=k;j<9;j++){double t=a[k,j];a[k,j]=a[pivot,j];a[pivot,j]=t;}
   double d=a[k,k];for(int j=k;j<9;j++)a[k,j]/=d;
   for(int i=0;i<8;i++)if(i!=k){d=a[i,k];for(int j=k;j<9;j++)a[i,j]-=d*a[k,j];}
  }
  double[] h=new double[8];for(int i=0;i<8;i++)h[i]=a[i,8];return h;
 }
 static byte[] Bytes(Bitmap image) {
  var data=image.LockBits(new Rectangle(0,0,image.Width,image.Height),ImageLockMode.ReadOnly,PixelFormat.Format32bppArgb);
  try {byte[] bytes=new byte[image.Width*image.Height*4];for(int y=0;y<image.Height;y++)Marshal.Copy(IntPtr.Add(data.Scan0,y*data.Stride),bytes,y*image.Width*4,image.Width*4);return bytes;}
  finally{image.UnlockBits(data);}
 }
 static Bitmap Decode(byte[] bytes) {
  using(var stream=new MemoryStream(bytes))using(var original=Image.FromStream(stream,true,true)) {
   if(original.Width*(long)original.Height>64L*1024*1024)throw new Exception("GRG image exceeds 64 megapixels.");
   var image=new Bitmap(original.Width,original.Height,PixelFormat.Format32bppArgb);
   using(var g=Graphics.FromImage(image)){g.CompositingMode=System.Drawing.Drawing2D.CompositingMode.SourceCopy;g.DrawImageUnscaled(original,0,0);}return image;
  }
 }
 public static void Run() {
  try {
   var init=json.Deserialize<GrgRequest>(Console.ReadLine());var layers=new List<Layer>();
   foreach(var spec in init.layers)using(var image=Decode(File.ReadAllBytes(spec.path))) {
    var l=new Layer { w=image.Width,h=image.Height,pixels=Bytes(image),transform=Transform(spec.corners),a=Convert.ToByte(spec.color.Substring(0,2),16)/255.0,b=Convert.ToByte(spec.color.Substring(2,2),16)/255.0,g=Convert.ToByte(spec.color.Substring(4,2),16)/255.0,r=Convert.ToByte(spec.color.Substring(6,2),16)/255.0 };layers.Add(l);
   }
   Send(new {ready=true});string line;
   while((line=Console.ReadLine())!=null) {
    var req=json.Deserialize<GrgRequest>(line);using(var tile=Decode(Convert.FromBase64String(req.tile))) {
     if(tile.Width!=256||tile.Height!=256)throw new Exception("Base tile must be 256 by 256.");
     byte[] data=Bytes(tile);int changed=0;double n=Math.Pow(2,req.z);
     for(int py=0;py<256;py++) {
      double gy=req.y+(py+0.5)/256.0;
      double lat=req.mercator?Math.Atan(Math.Sinh(Math.PI*(1-2*gy/n)))*180/Math.PI:90-gy/n*180;
      for(int px=0;px<256;px++) {
       double lon=(req.x+(px+0.5)/256.0)/(req.mercator?n:2*n)*360-180;int dest=(py*256+px)*4;bool touched=false;
       foreach(var layer in layers) {
        double[] h=layer.transform;double denom=h[6]*lon+h[7]*lat+1;
        if(Math.Abs(denom)<1e-15)continue;
        double u=(h[0]*lon+h[1]*lat+h[2])/denom,v=(h[3]*lon+h[4]*lat+h[5])/denom;
        if(u<0||u>=1||v<0||v>=1)continue;
        // Bilinear, premultiplied-alpha sampling avoids dark transparent edges.
        double ix=u*layer.w-0.5,iy=v*layer.h-0.5;int x0=(int)Math.Floor(ix),y0=(int)Math.Floor(iy);double fx=ix-x0,fy=iy-y0;
        double alpha=0,blue=0,green=0,red=0;
        for(int dy=0;dy<2;dy++)for(int dx=0;dx<2;dx++){
         int sx=Math.Max(0,Math.Min(layer.w-1,x0+dx)),sy=Math.Max(0,Math.Min(layer.h-1,y0+dy));int p=(sy*layer.w+sx)*4;
         double weight=(dx==0?1-fx:fx)*(dy==0?1-fy:fy),a=layer.pixels[p+3]/255.0*weight;
         alpha+=a;blue+=layer.pixels[p]*a;green+=layer.pixels[p+1]*a;red+=layer.pixels[p+2]*a;
        }
        alpha*=layer.a;if(alpha<=0)continue;
        blue*=layer.a*layer.b;green*=layer.a*layer.g;red*=layer.a*layer.r;
        double da=data[dest+3]/255.0,oa=alpha+da*(1-alpha);
        data[dest]=(byte)Math.Max(0,Math.Min(255,Math.Round((blue+data[dest]*da*(1-alpha))/oa)));
        data[dest+1]=(byte)Math.Max(0,Math.Min(255,Math.Round((green+data[dest+1]*da*(1-alpha))/oa)));
        data[dest+2]=(byte)Math.Max(0,Math.Min(255,Math.Round((red+data[dest+2]*da*(1-alpha))/oa)));
        data[dest+3]=(byte)Math.Round(oa*255);touched=true;
       }
       if(touched)changed++;
      }
     }
     if(changed==0){Send(new {tile=req.tile,pixels=0});continue;}
     var bits=tile.LockBits(new Rectangle(0,0,256,256),ImageLockMode.WriteOnly,PixelFormat.Format32bppArgb);
     try{for(int y=0;y<256;y++)Marshal.Copy(data,y*256*4,IntPtr.Add(bits.Scan0,y*bits.Stride),256*4);}finally{tile.UnlockBits(bits);}
     using(var output=new MemoryStream()){tile.Save(output,ImageFormat.Png);Send(new {tile=Convert.ToBase64String(output.ToArray()),pixels=changed});}
    }
   }
  }catch(Exception e){Send(new {error=e.Message});}
 }
}
