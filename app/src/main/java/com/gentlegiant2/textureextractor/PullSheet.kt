package com.gentlegiant2.textureextractor

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.content.Context
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.InsetDrawable
import android.view.Gravity
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.widget.FrameLayout
import android.widget.LinearLayout
import kotlin.math.abs

/**
 * A panel at the bottom of the screen with a little tab on top. Swipe it down to tuck it away until only the tab shows,
 * and pull the tab up (or tap it) to bring it back. `moved` is told how much of the screen the panel covers.
 */
@SuppressLint("ViewConstructor", "ClickableViewAccessibility")
class PullSheet(context: Context, private val body: View, private val moved: (Int) -> Unit) : LinearLayout(context) {
    var tucked = false
        private set
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private val tab = FrameLayout(context)
    private var downX = 0f
    private var downY = 0f
    private var from = 0f
    private var dragging = false
    private var speed: VelocityTracker? = null
    private var slide: ValueAnimator? = null

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER_HORIZONTAL
        val shape = GradientDrawable().apply {
            setColor(Ui.SURFACE)
            val r = dp(14).toFloat()
            cornerRadii = floatArrayOf(r, r, r, r, 0f, 0f, 0f, 0f)
            setStroke(dp(1), Ui.RAISED)
        }
        // The bottom line is pushed out of sight, so the tab runs into the panel.
        tab.background = InsetDrawable(shape, 0, 0, 0, -dp(2))
        tab.addView(View(context).apply { background = rounded(Ui.DIM, dp(2)) },
            FrameLayout.LayoutParams(dp(36), dp(4), Gravity.CENTER))
        tab.isClickable = true
        tab.isFocusable = true
        tab.contentDescription = "Hide menu"
        tab.setOnClickListener { tuck(!tucked) }
        addView(tab, LayoutParams(dp(96), dp(32)))
        addView(body, LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { topMargin = -dp(1) })
        // The tab is drawn last, over the panel's top line.
        setChildrenDrawingOrderEnabled(true)
    }

    override fun getChildDrawingOrder(childCount: Int, i: Int) = childCount - 1 - i

    /** Makes sliders wait to see which way a finger goes before they follow it. */
    override fun shouldDelayChildPressedState() = true

    /** How far down the panel goes when tucked away: the tab stays just above the navigation bar. */
    private fun reach(): Float {
        val bar = rootWindowInsets?.getInsets(WindowInsets.Type.systemBars())?.bottom ?: 0
        return (height - tab.height - bar).coerceAtLeast(0).toFloat()
    }

    private fun place(y: Float) {
        translationY = y
        val most = reach()
        val open = if (most > 0) (1 - y / most).coerceIn(0f, 1f) else 1f
        body.alpha = open
        body.visibility = if (open > 0.001f) View.VISIBLE else View.INVISIBLE
        moved((body.height * open).toInt())
    }

    fun tuck(away: Boolean, animate: Boolean = true) {
        tucked = away
        tab.contentDescription = if (away) "Show menu" else "Hide menu"
        slide?.cancel()
        val to = if (away) reach() else 0f
        if (!animate) {
            place(to)
            return
        }
        slide = ValueAnimator.ofFloat(translationY, to).apply {
            duration = 200
            addUpdateListener { place(it.animatedValue as Float) }
            start()
        }
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        super.onLayout(changed, l, t, r, b)
        if (!dragging && slide?.isRunning != true) place(if (tucked) reach() else 0f)
    }

    private fun press(e: MotionEvent) {
        slide?.cancel()
        downX = e.rawX
        downY = e.rawY
        dragging = false
        speed?.recycle()
        speed = VelocityTracker.obtain()
        track(e)
    }

    /** Speed is measured on the screen, because the panel itself moves under the finger. */
    private fun track(e: MotionEvent) {
        val on = MotionEvent.obtain(e)
        on.setLocation(e.rawX, e.rawY)
        speed?.addMovement(on)
        on.recycle()
    }

    private fun startsDrag(e: MotionEvent): Boolean {
        val dx = e.rawX - downX
        val dy = e.rawY - downY
        if (abs(dy) <= slop || abs(dy) <= abs(dx) || (dy > 0) == tucked) return false
        downY = e.rawY
        from = translationY
        parent.requestDisallowInterceptTouchEvent(true)
        return true
    }

    override fun onInterceptTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> press(e)
            MotionEvent.ACTION_MOVE -> {
                track(e)
                if (!dragging) dragging = startsDrag(e)
            }
        }
        return dragging
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                // The room beside the tab belongs to the picture behind.
                val beside = e.y < body.top && (e.x < tab.left || e.x > tab.right)
                if (beside || (tucked && e.y >= body.top)) return false
                press(e)
            }
            MotionEvent.ACTION_MOVE -> {
                track(e)
                if (!dragging) dragging = startsDrag(e)
                if (dragging) place((from + e.rawY - downY).coerceIn(0f, reach()))
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                if (dragging) {
                    track(e)
                    speed?.computeCurrentVelocity(1000)
                    val down = speed?.yVelocity ?: 0f
                    dragging = false
                    // A flick decides by itself, otherwise the nearer end wins.
                    tuck(if (abs(down) > dp(400)) down > 0 else translationY > reach() / 2)
                }
                speed?.recycle()
                speed = null
            }
        }
        return true
    }
}
