# libcolmap_android.so finds these by name.
-keep class sfm.engine.SfmNative { native <methods>; }
-keepclassmembers class * implements sfm.engine.SfmNative$Listener {
    void onProgress(int, double, java.lang.String);
}
-keep interface sfm.engine.SfmNative$Listener { *; }
