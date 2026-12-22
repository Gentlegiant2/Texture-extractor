package com.gentlegiant2.textureextractor

import android.app.Activity
import android.os.Bundle
import android.view.Gravity
import android.widget.TextView

class MainActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val version = packageManager.getPackageInfo(packageName, 0).versionName
        setContentView(TextView(this).apply {
            text = "Texture Extractor\nversion $version"
            textSize = 24f
            gravity = Gravity.CENTER
        })
    }
}
