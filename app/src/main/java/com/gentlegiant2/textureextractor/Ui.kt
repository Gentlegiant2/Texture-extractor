package com.gentlegiant2.textureextractor

import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Outline
import android.graphics.Typeface
import android.graphics.drawable.ClipDrawable
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.RippleDrawable
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.ViewOutlineProvider
import android.view.Window
import android.view.WindowInsets
import android.widget.Button
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import kotlin.math.roundToInt

/** The app's look: its colors and the few kinds of controls every screen is built from. */
object Ui {
    const val BG = 0xFF0B0C0E.toInt()
    const val SURFACE = 0xFF141619.toInt()
    const val RAISED = 0xFF2A2E34.toInt()
    const val TRACK = 0xFF1C1F23.toInt()
    const val TEXT = 0xFFF3F4F6.toInt()
    const val DIM = 0xFF9AA1AB.toInt()
    const val ACCENT = 0xFFD4F25A.toInt()
    const val ON_ACCENT = 0xFF10130A.toInt()
    const val DANGER = 0xFFFF7A7A.toInt()
    /** Behind controls that sit on top of a picture. */
    const val GLASS = 0xC80B0C0E.toInt()

    val medium: Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
}

fun Context.dp(v: Number): Int = (v.toFloat() * resources.displayMetrics.density).roundToInt()
fun View.dp(v: Number): Int = context.dp(v)

fun rounded(color: Int, radius: Int, line: Int = 0, lineWidth: Int = 0) = GradientDrawable().apply {
    setColor(color)
    cornerRadius = radius.toFloat()
    if (lineWidth > 0) setStroke(lineWidth, line)
}

/** A background that ripples when touched. */
fun pressable(content: Drawable?, radius: Int): Drawable =
    RippleDrawable(ColorStateList.valueOf(0x33FFFFFF), content, rounded(Color.WHITE, radius))

/** Cuts a view's corners round, pictures included. */
fun View.roundCorners(radius: Int) {
    outlineProvider = object : ViewOutlineProvider() {
        override fun getOutline(view: View, outline: Outline) = outline.setRoundRect(0, 0, view.width, view.height, radius.toFloat())
    }
    clipToOutline = true
}

/** Adds room for the status and navigation bars to the view's own padding. */
fun View.clearOfBars(top: Boolean = true, bottom: Boolean = true) {
    val left = paddingLeft
    val above = paddingTop
    val right = paddingRight
    val below = paddingBottom
    setOnApplyWindowInsetsListener { v, insets ->
        val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
        v.setPadding(left + bars.left, above + if (top) bars.top else 0, right + bars.right, below + if (bottom) bars.bottom else 0)
        insets
    }
}

/** Grayed out and not to be tapped, or normal. */
fun View.usable(on: Boolean) {
    isEnabled = on
    alpha = if (on) 1f else 0.35f
}

fun Context.label(value: CharSequence, size: Float, color: Int = Ui.TEXT, medium: Boolean = false) = TextView(this).apply {
    text = value
    textSize = size
    setTextColor(color)
    if (medium) typeface = Ui.medium
}

/** A plain filled button. */
fun Context.pill(value: CharSequence, fill: Int, ink: Int, height: Int = 48, radius: Int = 14, size: Float = 14f, action: () -> Unit) =
    Button(this).apply {
        text = value
        isAllCaps = false
        textSize = size
        setTextColor(ink)
        typeface = Ui.medium
        background = pressable(rounded(fill, dp(radius)), dp(radius))
        stateListAnimator = null
        minHeight = dp(height)
        minimumHeight = dp(height)
        minWidth = 0
        minimumWidth = 0
        setPadding(dp(16), 0, dp(16), 0)
        setOnClickListener { action() }
    }

/** A round button with only an icon. The description is read out to people who can't see it. */
fun Context.iconButton(icon: Int, description: String, fill: Int = 0, tint: Int = Ui.TEXT, action: () -> Unit) =
    ImageButton(this).apply {
        setImageResource(icon)
        imageTintList = ColorStateList.valueOf(tint)
        background = pressable(if (fill != 0) rounded(fill, dp(22)) else null, dp(22))
        contentDescription = description
        scaleType = ImageView.ScaleType.CENTER
        setPadding(0, 0, 0, 0)
        setOnClickListener { action() }
    }

/** An icon over a short name, for toolbars. */
class Tool(context: Context, icon: Int, name: String, action: () -> Unit) : LinearLayout(context) {
    private val image = ImageView(context).apply { setImageResource(icon); imageTintList = ColorStateList.valueOf(Ui.TEXT) }
    private val caption = context.label(name, 12f, medium = true).apply { gravity = Gravity.CENTER }

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER
        background = pressable(null, dp(14))
        isClickable = true
        isFocusable = true
        minimumHeight = dp(60)
        addView(image, LayoutParams(dp(24), dp(24)))
        addView(caption, LayoutParams(WRAP_CONTENT, WRAP_CONTENT).apply { topMargin = dp(6) })
        setOnClickListener { action() }
    }

    fun name(value: String) { caption.text = value }

    fun tint(color: Int) {
        image.imageTintList = ColorStateList.valueOf(color)
        caption.setTextColor(color)
    }
}

/** One choice out of a few, side by side. With bright, the chosen one turns white. */
class Segmented(
    context: Context, names: List<String>, private val bright: Boolean = false, fill: Int = Ui.BG,
    height: Int = 40, round: Int = 14, private val picked: (Int) -> Unit,
) : LinearLayout(context) {
    private val inner = dp(round - 4)
    private val items = names.mapIndexed { i, name ->
        context.pill(name, 0, Ui.DIM, height, round - 4, 13f) {
            selected = i
            picked(i)
        }.apply { setPadding(dp(4), 0, dp(4), 0) }
    }

    var selected = 0
        set(value) { field = value; paint() }

    init {
        background = rounded(fill, dp(round), Ui.RAISED, dp(1))
        setPadding(dp(4), dp(4), dp(4), dp(4))
        for ((i, b) in items.withIndex()) addView(b, LayoutParams(0, dp(height), 1f).apply { if (i > 0) leftMargin = dp(2) })
        paint()
    }

    private fun paint() {
        for ((i, b) in items.withIndex()) {
            val on = i == selected
            b.isSelected = on
            b.background = pressable(if (on) rounded(if (bright) Ui.TEXT else Ui.RAISED, inner) else null, inner)
            b.setTextColor(if (!on) Ui.DIM else if (bright) Ui.BG else Ui.TEXT)
        }
    }
}

private fun track(context: Context, height: Int): LayerDrawable {
    val round = context.dp(height) / 2
    val fill = ClipDrawable(rounded(Ui.ACCENT, round), Gravity.START, ClipDrawable.HORIZONTAL)
    return LayerDrawable(arrayOf(rounded(Ui.RAISED, round), fill)).apply {
        setId(0, android.R.id.background)
        setId(1, android.R.id.progress)
        for (i in 0..1) {
            setLayerHeight(i, context.dp(height))
            setLayerGravity(i, Gravity.CENTER_VERTICAL)
        }
    }
}

/** A thin bar that fills up, out of 100. */
fun Context.progressLine() = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
    isIndeterminate = false
    max = 100
    progressDrawable = track(context, 6)
    minHeight = dp(6)
    maxHeight = dp(6)
}

/** A name, its value, and a track to drag. */
class Slider(context: Context, name: String, top: Int, start: Int, private val show: (Int) -> String, private val changed: (Int) -> Unit) :
    LinearLayout(context) {
    /** Called when the finger lifts, for settings too slow to follow while it moves. */
    var released: (Int) -> Unit = {}

    private val title = context.label(name, 13f, Ui.DIM)
    private val value = context.label(show(start), 13f, medium = true)
    private val bar = SeekBar(context)

    var progress: Int
        get() = bar.progress
        set(v) { bar.progress = v }

    /** Writes the value again, after what it stands for has changed some other way. */
    fun refresh() { value.text = show(bar.progress) }

    init {
        orientation = VERTICAL
        addView(LinearLayout(context).apply {
            addView(title, LayoutParams(0, WRAP_CONTENT, 1f))
            addView(value)
        })
        bar.max = top
        bar.progress = start
        bar.progressDrawable = track(context, 4)
        bar.thumb = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(Ui.TEXT)
            setSize(dp(22), dp(22))
        }
        bar.splitTrack = false
        bar.background = null
        bar.contentDescription = name
        bar.setPadding(dp(11), dp(6), dp(11), dp(6))
        bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(s: SeekBar, v: Int, user: Boolean) { value.text = show(v); changed(v) }
            override fun onStartTrackingTouch(s: SeekBar) {}
            override fun onStopTrackingTouch(s: SeekBar) { released(s.progress) }
        })
        // The thumb needs room past the ends of the track, so the bar reaches a little wider than the text above it.
        addView(bar, LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { leftMargin = -dp(9); rightMargin = -dp(9) })
    }

    /** Puts name, track and value side by side, for a long list of settings. */
    fun oneLine(nameWidth: Int = 78, valueWidth: Int = 34): Slider {
        removeAllViews()
        for (v in listOf(title, value)) (v.parent as ViewGroup).removeView(v)
        orientation = HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        value.gravity = Gravity.END
        addView(title, LayoutParams(dp(nameWidth), WRAP_CONTENT))
        bar.setPadding(dp(11), dp(7), dp(11), dp(7))
        addView(bar, LayoutParams(0, WRAP_CONTENT, 1f))
        addView(value, LayoutParams(dp(valueWidth), WRAP_CONTENT))
        return this
    }

    fun active(on: Boolean) {
        bar.isEnabled = on
        alpha = if (on) 1f else 0.35f
    }
}

/** A menu or a question that comes up from the bottom of the screen. */
class Sheet(private val context: Context) {
    private val dialog = Dialog(context)
    private val body = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(12), dp(16), dp(12), dp(16))
    }

    init {
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        dialog.setContentView(ScrollView(context).apply {
            background = GradientDrawable().apply {
                setColor(Ui.SURFACE)
                val r = dp(24).toFloat()
                cornerRadii = floatArrayOf(r, r, r, r, 0f, 0f, 0f, 0f)
                setStroke(dp(1), Ui.RAISED)
            }
            addView(body)
        })
        dialog.window!!.apply {
            setBackgroundDrawable(ColorDrawable(0))
            setGravity(Gravity.BOTTOM)
            setLayout(MATCH_PARENT, WRAP_CONTENT)
            setDimAmount(0.6f)
        }
    }

    fun title(value: String, under: String? = null) = apply {
        body.addView(context.label(value, 18f, medium = true).apply { setPadding(dp(12), dp(4), dp(12), dp(4)) })
        if (under != null) body.addView(context.label(under, 13f, Ui.DIM).apply { setPadding(dp(12), 0, dp(12), dp(8)) })
    }

    fun text(value: String) = apply {
        body.addView(context.label(value, 14f, Ui.DIM).apply {
            setLineSpacing(0f, 1.3f)
            setPadding(dp(12), dp(8), dp(12), dp(8))
        })
    }

    fun view(v: View) = apply {
        body.addView(v, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply {
            setMargins(context.dp(12), context.dp(8), context.dp(12), context.dp(8))
        })
    }

    fun item(icon: Int, name: String, value: String? = null, color: Int = Ui.TEXT, action: () -> Unit) = apply {
        body.addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            background = pressable(null, dp(14))
            isClickable = true
            isFocusable = true
            setPadding(dp(12), 0, dp(12), 0)
            minimumHeight = dp(54)
            addView(ImageView(context).apply { setImageResource(icon); imageTintList = ColorStateList.valueOf(color) },
                LinearLayout.LayoutParams(dp(22), dp(22)))
            addView(context.label(name, 16f, color).apply { setPadding(dp(16), 0, 0, 0) }, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))
            if (value != null) addView(context.label(value, 14f, Ui.DIM))
            setOnClickListener { dialog.dismiss(); action() }
        }, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
    }

    /** Cancel and one other button. */
    fun confirm(name: String, color: Int, action: () -> Unit) = apply {
        view(LinearLayout(context).apply {
            addView(context.pill("Cancel", Ui.RAISED, Ui.TEXT) { dialog.dismiss() }, LinearLayout.LayoutParams(0, dp(48), 1f))
            addView(context.pill(name, color, Ui.BG) { dialog.dismiss(); action() },
                LinearLayout.LayoutParams(0, dp(48), 1f).apply { leftMargin = dp(10) })
        })
    }

    fun show() = dialog.show()
    fun dismiss() = dialog.dismiss()
}
