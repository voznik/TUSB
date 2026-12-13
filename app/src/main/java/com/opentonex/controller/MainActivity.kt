package com.opentonex.controller

import android.Manifest
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.hardware.usb.UsbManager
import android.os.Bundle
import androidx.core.content.ContextCompat
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.material3.windowsizeclass.ExperimentalMaterial3WindowSizeClassApi
import androidx.compose.material3.windowsizeclass.calculateWindowSizeClass
import androidx.compose.runtime.getValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.opentonex.controller.connection.FakePedalConnection
import com.opentonex.controller.connection.PedalConnection
import com.opentonex.controller.connection.UsbPedalConnection
import com.opentonex.controller.library.ToneModelLibrary
import com.opentonex.controller.looper.LooperDebugReceiver
import com.opentonex.controller.looper.TusbLooperAdapter
import com.opentonex.controller.midi.MidiController
import com.opentonex.controller.midi.PedalMidiActionHandler
import com.opentonex.controller.ui.PedalViewModel
import com.opentonex.controller.ui.ToneXApp
import com.opentonex.controller.ui.theme.ToneXTheme
import com.opentonex.controller.update.UpdateViewModel
import com.opentonex.controller.usb.UsbSerialTransport
import com.opentonex.looper.audio.NativeLooperBridge
import com.opentonex.looper.audio.UsbAudioDeviceFinder
import com.opentonex.looper.controller.LooperController
import com.opentonex.looper.ui.LooperScreen
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import java.io.File

class MainActivity : ComponentActivity() {
    // A Activity e o Compose precisam da MESMA instancia do ViewModel para que o MIDI
    // (criado aqui) e a UI (viewModel() no Compose) enxerguem o mesmo estado do pedal.
    private val pedalViewModel: PedalViewModel by viewModels()
    private var midiController: MidiController? = null
    // Mesma instancia que activityUpdateViewModel() usa no Compose (dialogo e Menu).
    private val updateViewModel: UpdateViewModel by viewModels()

    private val looperScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private var looperDeviceFinder: UsbAudioDeviceFinder? = null
    private var looperAdapter: TusbLooperAdapter? = null
    private var looperController: LooperController? = null
    private var debugReceiver: LooperDebugReceiver? = null

    @OptIn(ExperimentalMaterial3WindowSizeClassApi::class)
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val midi = MidiController(
            context = applicationContext,
            handler = PedalMidiActionHandler(pedalViewModel)
        )
        midiController = midi

        val adapter = TusbLooperAdapter(pedalViewModel, looperScope)
        val deviceFinder = UsbAudioDeviceFinder(applicationContext)
        val looper = LooperController(
            nativeApi = NativeLooperBridge(),
            pedalBridge = adapter,
            deviceFinder = deviceFinder,
            appContext = applicationContext
        )
        adapter.attachMidi(midi, looper)
        looperAdapter = adapter
        looperDeviceFinder = deviceFinder
        looperController = looper

        if ((applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            val receiver = LooperDebugReceiver(
                pedalViewModel = pedalViewModel,
                looperController = looper,
                deviceFinder = deviceFinder,
                createRealConnection = { createRealConnection() },
                scope = looperScope
            )
            ContextCompat.registerReceiver(
                this,
                receiver,
                IntentFilter(LooperDebugReceiver.ACTION),
                ContextCompat.RECEIVER_EXPORTED
            )
            debugReceiver = receiver
        }

        pedalViewModel.toneModels.attach(ToneModelLibrary(File(filesDir, "tone-models")))
        updateViewModel.checkIfDue()
        setContent {
            val windowSizeClass = calculateWindowSizeClass(this)
            val menuState = pedalViewModel.menu.collectAsStateWithLifecycle()
            ToneXTheme(theme = menuState.value.theme) {
                ToneXApp(
                    windowSizeClass = windowSizeClass,
                    onCreateRealConnection = { createRealConnection() },
                    onCreateFakeConnection = { FakePedalConnection() },
                    onResolveCaptureDirectory = { resolveCaptureDirectory() },
                    midiController = midi,
                    viewModel = pedalViewModel,
                    looperContent = {
                        val directMonitor by adapter.directMonitorEnabled.collectAsStateWithLifecycle()
                        val micPermissionLauncher = rememberLauncherForActivityResult(
                            contract = ActivityResultContracts.RequestPermission()
                        ) { granted ->
                            if (granted) {
                                looper.startEngine()
                            }
                        }
                        LooperScreen(
                            controller = looper,
                            onExportDirectory = { resolveLooperExportDirectory() },
                            directMonitorEnabled = directMonitor,
                            onDirectMonitorChange = adapter::setDirectMonitor,
                            onRequestMicPermission = {
                                micPermissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
                            }
                        )
                    }
                )
            }
        }
    }

    override fun onDestroy() {
        debugReceiver?.let {
            runCatching { unregisterReceiver(it) }
        }
        debugReceiver = null
        looperController?.release()
        looperController = null
        looperDeviceFinder?.release()
        looperDeviceFinder = null
        looperAdapter = null
        looperScope.cancel()
        midiController?.release()
        midiController = null
        super.onDestroy()
    }

    private suspend fun createRealConnection(): PedalConnection? {
        val manager = getSystemService(UsbManager::class.java)
        val transport = UsbSerialTransport.connect(this, manager) ?: return null
        return UsbPedalConnection(transport)
    }

    private fun resolveCaptureDirectory(): File {
        val externalRoot = getExternalFilesDir(null)
        return File(externalRoot ?: filesDir, "event-captures")
    }

    private fun resolveLooperExportDirectory(): File {
        val externalRoot = getExternalFilesDir(null)
        return File(externalRoot ?: filesDir, "looper-exports")
    }
}
