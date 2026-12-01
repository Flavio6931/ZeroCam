package com.zerocam.mobile

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ImageFormat
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.SurfaceTexture
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.media.Image
import android.media.ImageReader
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.util.AttributeSet
import android.util.Size
import android.view.Surface
import android.view.TextureView
import android.view.View
import android.widget.ImageButton
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import com.google.zxing.BarcodeFormat
import com.google.zxing.BinaryBitmap
import com.google.zxing.ChecksumException
import com.google.zxing.DecodeHintType
import com.google.zxing.FormatException
import com.google.zxing.NotFoundException
import com.google.zxing.PlanarYUVLuminanceSource
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader
import java.util.EnumMap
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.abs

/**
 * Vista ligera de retícula cuadrada con fondo atenuado y esquinas iluminadas para guiar el escaneo QR.
 */
class QrReticleOverlayView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    private val scrimPaint = Paint().apply {
        color = Color.parseColor("#880F1117")
        style = Paint.Style.FILL
    }
    private val borderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#332D7DFF")
        style = Paint.Style.STROKE
        strokeWidth = dp(1.5f)
    }
    private val cornerPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#2D7DFF")
        style = Paint.Style.STROKE
        strokeWidth = dp(3.5f)
        strokeCap = Paint.Cap.ROUND
    }

    /** Actualiza el color de la retícula (#2D7DFF buscando, #22C55E verificado, #F59E0B advertencia). */
    fun setAccentColor(color: Int) {
        if (cornerPaint.color != color) {
            cornerPaint.color = color
            borderPaint.color = (color and 0x00FFFFFF) or 0x33000000
            invalidate()
        }
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) return

        val box = minOf(w, h) * 0.68f
        val left = (w - box) * 0.5f
        val top = (h - box) * 0.5f
        val right = left + box
        val bottom = top + box

        // Sombrea el exterior sin requerir capas offscreen.
        canvas.drawRect(0f, 0f, w, top, scrimPaint)
        canvas.drawRect(0f, bottom, w, h, scrimPaint)
        canvas.drawRect(0f, top, left, bottom, scrimPaint)
        canvas.drawRect(right, top, w, bottom, scrimPaint)

        canvas.drawRect(left, top, right, bottom, borderPaint)

        val cornerLen = box * 0.14f
        // Superior izquierda
        canvas.drawLine(left, top, left + cornerLen, top, cornerPaint)
        canvas.drawLine(left, top, left, top + cornerLen, cornerPaint)
        // Superior derecha
        canvas.drawLine(right, top, right - cornerLen, top, cornerPaint)
        canvas.drawLine(right, top, right, top + cornerLen, cornerPaint)
        // Inferior izquierda
        canvas.drawLine(left, bottom, left + cornerLen, bottom, cornerPaint)
        canvas.drawLine(left, bottom, left, bottom - cornerLen, cornerPaint)
        // Inferior derecha
        canvas.drawLine(right, bottom, right - cornerLen, bottom, cornerPaint)
        canvas.drawLine(right, bottom, right, bottom - cornerLen, cornerPaint)
    }

    private fun dp(value: Float): Float = value * resources.displayMetrics.density
}

/**
 * Escáner Camera2 + ZXing puro (sin Play Services) para vincular ZeroCam Mobile por Wi-Fi mediante QR.
 */
class QrScannerActivity : AppCompatActivity() {

    companion object {
        const val EXTRA_QR_RAW = "extra_qr_raw"

        private const val DECODE_MIN_INTERVAL_MS = 150L
        private const val HINT_RESET_DELAY_MS = 2200L
        private const val DEFAULT_HINT = "Apunta al código QR en ZeroCam PC (Ajustes → Red y Seguridad)"

        /**
         * Intenta decodificar un código QR desde el plano Y (luminancia) probando recorte central,
         * fotograma completo, rotación 90° e inversión de contraste para máxima fiabilidad en vertical.
         */
        internal fun decodeQrFromYPlane(
            yData: ByteArray,
            width: Int,
            height: Int,
            reader: QRCodeReader,
            hints: Map<DecodeHintType, Any>
        ): String? {
            if (width <= 0 || height <= 0 || yData.size < width * height) return null

            val minDim = minOf(width, height)
            val cropSize = (minDim * 0.85f).toInt().coerceIn(1, minDim)
            val left = (width - cropSize) / 2
            val top = (height - cropSize) / 2

            fun tryDecode(source: PlanarYUVLuminanceSource): String? = try {
                reader.decode(BinaryBitmap(HybridBinarizer(source)), hints).text
            } catch (_: NotFoundException) {
                null
            } catch (_: ChecksumException) {
                null
            } catch (_: FormatException) {
                null
            } finally {
                reader.reset()
            }

            // 1. Recorte cuadrado centrado (rápido y alineado con la retícula).
            val centerSource = PlanarYUVLuminanceSource(yData, width, height, left, top, cropSize, cropSize, false)
            tryDecode(centerSource)?.let { return it }

            // 2. Fotograma completo sin rotar (QR descentrado o cercano).
            val fullSource = PlanarYUVLuminanceSource(yData, width, height, 0, 0, width, height, false)
            tryDecode(fullSource)?.let { return it }

            // 3. Recorte centrado rotado 90° horario (respaldo en dispositivos con orientación de sensor atípica).
            val rotated = ByteArray(cropSize * cropSize)
            for (y in 0 until cropSize) {
                val srcRowOffset = (top + y) * width + left
                val dstCol = cropSize - 1 - y
                for (x in 0 until cropSize) {
                    rotated[x * cropSize + dstCol] = yData[srcRowOffset + x]
                }
            }
            val rotatedSource = PlanarYUVLuminanceSource(rotated, cropSize, cropSize, 0, 0, cropSize, cropSize, false)
            tryDecode(rotatedSource)?.let { return it }

            // 4. Luminancia invertida (pantallas con reflejos o contraste invertido).
            return try {
                reader.decode(BinaryBitmap(HybridBinarizer(centerSource.invert())), hints).text
            } catch (_: NotFoundException) {
                null
            } catch (_: ChecksumException) {
                null
            } catch (_: FormatException) {
                null
            } finally {
                reader.reset()
            }
        }
    }

    private lateinit var textureView: TextureView
    private lateinit var reticleOverlay: QrReticleOverlayView
    private lateinit var dotQrStatus: View
    private lateinit var tvQrPill: TextView
    private lateinit var tvQrHint: TextView

    private val cameraLock = Any()
    private val scanCompleted = AtomicBoolean(false)
    @Volatile private var isClosing = false
    @Volatile private var lastDecodeAtMs = 0L

    private var cameraDevice: CameraDevice? = null
    private var captureSession: CameraCaptureSession? = null
    private var imageReader: ImageReader? = null
    private var previewSurface: Surface? = null
    private var backgroundThread: HandlerThread? = null
    private var backgroundHandler: Handler? = null
    private var previewSize: Size = Size(1280, 720)
    private var sensorOrientation: Int = 90
    private var yBuffer: ByteArray = ByteArray(0)

    private val qrReader = QRCodeReader()
    private val qrHints: Map<DecodeHintType, Any> = EnumMap<DecodeHintType, Any>(DecodeHintType::class.java).apply {
        put(DecodeHintType.POSSIBLE_FORMATS, listOf(BarcodeFormat.QR_CODE))
        put(DecodeHintType.CHARACTER_SET, "UTF-8")
        put(DecodeHintType.TRY_HARDER, true)
    }

    private val uiHandler = Handler(Looper.getMainLooper())
    private val resetHintRunnable = Runnable {
        if (!isFinishing && !isDestroyed && !scanCompleted.get()) {
            reticleOverlay.setAccentColor(Color.parseColor("#2D7DFF"))
            dotQrStatus.setBackgroundResource(R.drawable.dot_success)
            tvQrPill.text = "Escáner QR activo"
            tvQrHint.setTextColor(Color.parseColor("#9AA4B2"))
            tvQrHint.text = DEFAULT_HINT
        }
    }

    private val cameraPermLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) { granted ->
        if (granted) {
            if (textureView.isAvailable) {
                openCamera(textureView.width, textureView.height)
            }
        } else {
            dotQrStatus.setBackgroundResource(R.drawable.dot_warning)
            tvQrPill.text = "Permiso requerido"
            tvQrHint.setTextColor(Color.parseColor("#F59E0B"))
            tvQrHint.text = "Permiso de cámara requerido para escanear el código QR."
        }
    }

    private val surfaceListener = object : TextureView.SurfaceTextureListener {
        override fun onSurfaceTextureAvailable(surface: SurfaceTexture, width: Int, height: Int) {
            if (hasCameraPermission()) {
                openCamera(width, height)
            }
        }

        override fun onSurfaceTextureSizeChanged(surface: SurfaceTexture, width: Int, height: Int) {
            configureTransform(width, height)
        }

        override fun onSurfaceTextureDestroyed(surface: SurfaceTexture): Boolean {
            closeCamera()
            return true
        }

        override fun onSurfaceTextureUpdated(surface: SurfaceTexture) {}
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_qr_scanner)

        textureView = findViewById(R.id.qrTextureView)
        reticleOverlay = findViewById(R.id.qrReticleOverlay)
        dotQrStatus = findViewById(R.id.dotQrStatus)
        tvQrPill = findViewById(R.id.tvQrPill)
        tvQrHint = findViewById(R.id.tvQrHint)

        findViewById<ImageButton>(R.id.btnBackQr).setOnClickListener {
            setResult(RESULT_CANCELED)
            finish()
        }
    }

    override fun onResume() {
        super.onResume()
        isClosing = false
        startBackgroundThread()
        if (!hasCameraPermission()) {
            cameraPermLauncher.launch(Manifest.permission.CAMERA)
            return
        }
        if (textureView.isAvailable) {
            openCamera(textureView.width, textureView.height)
        } else {
            textureView.surfaceTextureListener = surfaceListener
        }
    }

    override fun onPause() {
        isClosing = true
        uiHandler.removeCallbacks(resetHintRunnable)
        closeCamera()
        stopBackgroundThread()
        super.onPause()
    }

    override fun onDestroy() {
        isClosing = true
        uiHandler.removeCallbacks(resetHintRunnable)
        closeCamera()
        stopBackgroundThread()
        super.onDestroy()
    }

    private fun hasCameraPermission(): Boolean =
        ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED

    private fun startBackgroundThread() {
        synchronized(cameraLock) {
            if (backgroundThread != null) return
            val thread = HandlerThread("ZeroCamQrScanner").apply { start() }
            backgroundThread = thread
            backgroundHandler = Handler(thread.looper)
        }
    }

    private fun stopBackgroundThread() {
        val thread: HandlerThread?
        synchronized(cameraLock) {
            thread = backgroundThread
            backgroundThread = null
            backgroundHandler = null
        }
        if (thread != null) {
            thread.quitSafely()
            try {
                thread.join(500)
            } catch (_: InterruptedException) {
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun openCamera(viewWidth: Int, viewHeight: Int) {
        if (isClosing || scanCompleted.get() || !hasCameraPermission()) return
        val handler = synchronized(cameraLock) { backgroundHandler } ?: return
        val manager = getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val cameraId = selectCameraId(manager) ?: run {
            showCameraError("No se encontró ninguna cámara disponible.")
            return
        }

        try {
            val chars = manager.getCameraCharacteristics(cameraId)
            sensorOrientation = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
            val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val yuvSizes = map?.getOutputSizes(ImageFormat.YUV_420_888)
            val previewSizes = map?.getOutputSizes(SurfaceTexture::class.java)
            previewSize = chooseOptimalSize(yuvSizes ?: previewSizes)

            configureTransform(viewWidth, viewHeight)

            val reader = ImageReader.newInstance(
                previewSize.width,
                previewSize.height,
                ImageFormat.YUV_420_888,
                2
            ).apply {
                setOnImageAvailableListener({ r -> onFrameAvailable(r) }, handler)
            }

            synchronized(cameraLock) {
                if (isClosing) {
                    reader.close()
                    return
                }
                imageReader?.close()
                imageReader = reader
            }

            manager.openCamera(cameraId, object : CameraDevice.StateCallback() {
                override fun onOpened(camera: CameraDevice) {
                    synchronized(cameraLock) {
                        if (isClosing || scanCompleted.get()) {
                            camera.close()
                            return
                        }
                        cameraDevice = camera
                    }
                    createCameraSession(camera, chars)
                }

                override fun onDisconnected(camera: CameraDevice) {
                    synchronized(cameraLock) {
                        if (cameraDevice === camera) cameraDevice = null
                    }
                    camera.close()
                }

                override fun onError(camera: CameraDevice, error: Int) {
                    synchronized(cameraLock) {
                        if (cameraDevice === camera) cameraDevice = null
                    }
                    camera.close()
                    showCameraError("No se pudo abrir la cámara (error $error).")
                }
            }, handler)
        } catch (_: Exception) {
            showCameraError("No se pudo inicializar la cámara para escanear QR.")
        }
    }

    private fun createCameraSession(camera: CameraDevice, chars: CameraCharacteristics) {
        val handler = synchronized(cameraLock) { backgroundHandler } ?: return
        val reader = synchronized(cameraLock) { imageReader } ?: return
        val surfaceTexture = textureView.surfaceTexture ?: return

        try {
            surfaceTexture.setDefaultBufferSize(previewSize.width, previewSize.height)
            val surface = Surface(surfaceTexture)
            synchronized(cameraLock) {
                if (isClosing || cameraDevice == null || scanCompleted.get()) {
                    surface.release()
                    return
                }
                previewSurface?.release()
                previewSurface = surface
            }
            val readerSurface = reader.surface

            val requestBuilder = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW).apply {
                addTarget(surface)
                addTarget(readerSurface)
                val afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES) ?: IntArray(0)
                when {
                    afModes.contains(CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE) ->
                        set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE)
                    afModes.contains(CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO) ->
                        set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                    afModes.contains(CaptureRequest.CONTROL_AF_MODE_AUTO) ->
                        set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_AUTO)
                }
                set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON)
            }

            @Suppress("DEPRECATION")
            camera.createCaptureSession(
                listOf(surface, readerSurface),
                object : CameraCaptureSession.StateCallback() {
                    override fun onConfigured(session: CameraCaptureSession) {
                        synchronized(cameraLock) {
                            if (isClosing || cameraDevice == null || scanCompleted.get()) {
                                try {
                                    session.close()
                                } catch (_: Exception) {
                                }
                                return
                            }
                            captureSession = session
                        }
                        try {
                            session.setRepeatingRequest(requestBuilder.build(), null, handler)
                        } catch (_: Exception) {
                            showCameraError("Error iniciando vista previa del escáner.")
                        }
                    }

                    override fun onConfigureFailed(session: CameraCaptureSession) {
                        showCameraError("No se pudo configurar la sesión de cámara.")
                    }
                },
                handler
            )
        } catch (_: Exception) {
            showCameraError("Error preparando sesión de cámara.")
        }
    }

    private fun onFrameAvailable(reader: ImageReader) {
        val image = try {
            reader.acquireLatestImage()
        } catch (_: Exception) {
            null
        } ?: return

        try {
            if (isClosing || scanCompleted.get()) return
            val now = System.currentTimeMillis()
            if (now - lastDecodeAtMs < DECODE_MIN_INTERVAL_MS) return
            lastDecodeAtMs = now

            val w = image.width
            val h = image.height
            val yData = extractYPlane(image)
            val decoded = decodeQrFromYPlane(yData, w, h, qrReader, qrHints) ?: return
            handleDecodedQrText(decoded)
        } finally {
            try {
                image.close()
            } catch (_: Exception) {
            }
        }
    }

    private fun extractYPlane(image: Image): ByteArray {
        val width = image.width
        val height = image.height
        val needed = width * height
        val out = if (yBuffer.size == needed) yBuffer else ByteArray(needed).also { yBuffer = it }
        val yPlane = image.planes[0]
        val buf = yPlane.buffer
        val rowStride = yPlane.rowStride
        val pixelStride = yPlane.pixelStride
        if (pixelStride == 1 && rowStride == width) {
            buf.position(0)
            buf.get(out, 0, needed)
        } else if (pixelStride == 1) {
            for (row in 0 until height) {
                buf.position(row * rowStride)
                buf.get(out, row * width, width)
            }
        } else {
            var dstIdx = 0
            for (row in 0 until height) {
                val rowStart = row * rowStride
                for (col in 0 until width) {
                    out[dstIdx++] = buf.get(rowStart + col * pixelStride)
                }
            }
        }
        return out
    }

    private fun handleDecodedQrText(raw: String) {
        val parsed = WireProtocol.parseQrPairingPayload(raw)
        if (parsed == null) {
            runOnUiThread {
                if (isFinishing || isDestroyed || scanCompleted.get()) return@runOnUiThread
                reticleOverlay.setAccentColor(Color.parseColor("#F59E0B"))
                dotQrStatus.setBackgroundResource(R.drawable.dot_warning)
                tvQrPill.text = "QR no reconocido"
                tvQrHint.setTextColor(Color.parseColor("#F59E0B"))
                tvQrHint.text = "Código QR no pertenece a ZeroCam"
                uiHandler.removeCallbacks(resetHintRunnable)
                uiHandler.postDelayed(resetHintRunnable, HINT_RESET_DELAY_MS)
            }
            return
        }

        if (!scanCompleted.compareAndSet(false, true)) return
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            uiHandler.removeCallbacks(resetHintRunnable)
            reticleOverlay.setAccentColor(Color.parseColor("#22C55E"))
            dotQrStatus.setBackgroundResource(R.drawable.dot_success)
            tvQrPill.text = "QR verificado"
            tvQrHint.setTextColor(Color.parseColor("#22C55E"))
            tvQrHint.text = "Vinculando con ${parsed.name} (${parsed.ip})..."

            val data = Intent().apply {
                putExtra(EXTRA_QR_RAW, raw)
            }
            setResult(RESULT_OK, data)
            finish()
        }
    }

    private fun closeCamera() {
        val session: CameraCaptureSession?
        val device: CameraDevice?
        val reader: ImageReader?
        val surface: Surface?
        synchronized(cameraLock) {
            session = captureSession
            device = cameraDevice
            reader = imageReader
            surface = previewSurface
            captureSession = null
            cameraDevice = null
            imageReader = null
            previewSurface = null
        }
        try {
            session?.stopRepeating()
        } catch (_: Exception) {
        }
        try {
            session?.close()
        } catch (_: Exception) {
        }
        try {
            device?.close()
        } catch (_: Exception) {
        }
        try {
            reader?.close()
        } catch (_: Exception) {
        }
        try {
            surface?.release()
        } catch (_: Exception) {
        }
    }

    private fun selectCameraId(manager: CameraManager): String? {
        var fallback: String? = null
        for (id in manager.cameraIdList) {
            val chars = manager.getCameraCharacteristics(id)
            val facing = chars.get(CameraCharacteristics.LENS_FACING)
            if (facing == CameraCharacteristics.LENS_FACING_BACK) return id
            if (fallback == null) fallback = id
        }
        return fallback
    }

    private fun chooseOptimalSize(sizes: Array<Size>?): Size {
        if (sizes.isNullOrEmpty()) return Size(1280, 720)
        // Prefiere resoluciones rápidas de decodificación entre 640x480 y 1280x720.
        val candidates = sizes.filter { it.width in 640..1280 && it.height in 480..960 }
        val pool = if (candidates.isNotEmpty()) candidates else sizes.toList()
        val targetPixels = 1280 * 720
        return pool.minByOrNull { abs(it.width * it.height - targetPixels) } ?: Size(1280, 720)
    }

    private fun configureTransform(viewWidth: Int, viewHeight: Int) {
        if (viewWidth <= 0 || viewHeight <= 0) return
        val swapped = (sensorOrientation == 90 || sensorOrientation == 270)
        val bufW = if (swapped) previewSize.height.toFloat() else previewSize.width.toFloat()
        val bufH = if (swapped) previewSize.width.toFloat() else previewSize.height.toFloat()
        if (bufW <= 0f || bufH <= 0f) return

        val scale = maxOf(viewWidth / bufW, viewHeight / bufH)
        val sx = scale * bufW / viewWidth
        val sy = scale * bufH / viewHeight
        val matrix = Matrix()
        matrix.setScale(sx, sy, viewWidth * 0.5f, viewHeight * 0.5f)
        runOnUiThread {
            if (!isFinishing && !isDestroyed) {
                textureView.setTransform(matrix)
            }
        }
    }

    private fun showCameraError(message: String) {
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            reticleOverlay.setAccentColor(Color.parseColor("#EF4444"))
            dotQrStatus.setBackgroundResource(R.drawable.dot_warning)
            tvQrPill.text = "Cámara no disponible"
            tvQrHint.setTextColor(Color.parseColor("#EF4444"))
            tvQrHint.text = message
        }
    }
}
